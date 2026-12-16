// nxsh_compress.cpp — gzip, gunzip, zcat, bzip2, bunzip2, bzcat, xz, unxz,
// xzcat, lzma, unlzma, lzcat, zstd, unzstd and zstdcat, with the options and
// the messages of the real tools, on the streaming codecs of codec.hpp.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "codec.hpp"
#include "nxsh_cmd.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

namespace {

enum class Tool { Gzip, Bzip2, Xz, Lzma, Zstd };

struct Job {
    Tool tool = Tool::Gzip;
    bool decompress = false, to_stdout = false, keep = false, force = false, test = false, list = false;
    bool quiet = false, recursive = false, name = false, no_name = false, rm = false, extreme = false;
    int verbose = 0;
    int level = codec::kDefault;
    std::string suffix, out_file;
    std::vector<std::string> files;
    std::string prog;     // the name messages start with
    int status = 0;       // worst so far
    size_t longest = 7;   // bzip2 -v pads names to this
    uint64_t tot_c = 0, tot_u = 0, last_overhead = 0, tot_blocks = 0;   // -l totals
    uint32_t tot_checks = 0;
    int listed = 0;
    bool list_header = false;
};

const char* prog(Tool t) {
    switch (t) {
        case Tool::Gzip: return "gzip";
        case Tool::Bzip2: return "bzip2";
        case Tool::Xz: return "xz";
        case Tool::Lzma: return "xz";
        default: return "zstd";
    }
}

codec::Kind kind_of(Tool t) {
    switch (t) {
        case Tool::Gzip: return codec::Kind::Gzip;
        case Tool::Bzip2: return codec::Kind::Bzip2;
        case Tool::Xz: return codec::Kind::Xz;
        case Tool::Lzma: return codec::Kind::Lzma;
        default: return codec::Kind::Zstd;
    }
}

// Exit status: an error (1) wins over a warning (2) for gzip and xz.
void worst(Job& j, int code) {
    if (code == 0) return;
    if (j.tool == Tool::Bzip2) { j.status = std::max(j.status, code); return; }
    if (code == 1 || j.status == 0) j.status = code;
}

// Suffixes the tool takes off when it decompresses, and what replaces them.
std::vector<std::pair<std::string, std::string>> suffixes(const Job& j) {
    std::vector<std::pair<std::string, std::string>> v;
    if (!j.suffix.empty()) v.push_back({j.suffix, ""});
    switch (j.tool) {
        case Tool::Gzip: v.insert(v.end(), {{".gz", ""}, {"-gz", ""}, {".z", ""}, {"-z", ""}, {"_z", ""}, {".tgz", ".tar"}, {".taz", ".tar"}, {".Z", ""}}); break;
        case Tool::Bzip2: v.insert(v.end(), {{".bz2", ""}, {".bz", ""}, {".tbz2", ".tar"}, {".tbz", ".tar"}}); break;
        case Tool::Xz: v.insert(v.end(), {{".xz", ""}, {".txz", ".tar"}, {".lzma", ""}, {".tlz", ".tar"}}); break;
        case Tool::Lzma: v.insert(v.end(), {{".lzma", ""}, {".tlz", ".tar"}}); break;
        case Tool::Zstd: v.insert(v.end(), {{".zst", ""}, {".tzst", ".tar"}}); break;
    }
    return v;
}

std::string default_suffix(const Job& j) {
    if (!j.suffix.empty()) return j.suffix;
    switch (j.tool) {
        case Tool::Gzip: return ".gz";
        case Tool::Bzip2: return ".bz2";
        case Tool::Xz: return ".xz";
        case Tool::Lzma: return ".lzma";
        default: return ".zst";
    }
}

std::string fmt(const char* f, double v) {
    char b[64];
    snprintf(b, sizeof b, f, v);
    return b;
}

// xz's sizes: bytes below 10000 B, else KiB/MiB/... with one decimal.
std::string xz_nice(uint64_t v) {
    if (v < 10000) return std::to_string(v) + " B";
    static const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double d = (double)v;
    int u = 0;
    do { d /= 1024.0; u++; } while (d > 9999.9 && u < 4);
    return fmt("%.1f", d) + " " + units[u];
}

std::string xz_ratio(uint64_t comp, uint64_t unc) {
    double r = unc ? (double)comp / (double)unc : 16.0;
    return r > 9.999 ? std::string("> 9.999") : "= " + fmt("%.3f", r);
}

std::string zstd_hr(uint64_t v) {
    if (v < 1024) return std::to_string(v) + " B";
    static const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double d = (double)v;
    int u = 0;
    while (d >= 1024 && u < 4) { d /= 1024; u++; }
    return fmt(d < 10 ? "%.2f" : d < 100 ? "%.1f" : "%.0f", d) + " " + units[u];
}

// A 64 KiB reader over a file or the command's stdin.
struct Source {
    FILE* f = nullptr;
    const std::string* s = nullptr;
    size_t pos = 0;
    size_t read(char* buf, size_t cap) {
        if (f) return fread(buf, 1, cap, f);
        size_t n = std::min(cap, s->size() - pos);
        memcpy(buf, s->data() + pos, n);
        pos += n;
        return n;
    }
};

struct Result {
    bool ok = true;
    std::string err;
    uint64_t in = 0, out = 0;
    bool garbage = false;
    std::string orig_name;
    int64_t orig_mtime = 0;
    codec::Kind found = codec::Kind::None;
};

// Runs src through the tool's encoder or decoder into sink.
Result run_codec(Cmd& c, Job& j, Source& src, const codec::Sink& sink, const std::string& gz_name, int64_t gz_mtime) {
    Result r;
    std::vector<char> buf(64 * 1024);
    auto counted = [&](const char* p, size_t n) {
        r.out += n;
        return sink(p, n);
    };
    std::unique_ptr<codec::Filter> f;
    size_t n = src.read(buf.data(), buf.size());
    if (j.decompress) {
        codec::Kind k = kind_of(j.tool);
        codec::Kind seen = codec::sniff(buf.data(), n);
        if (j.tool == Tool::Gzip && seen == codec::Kind::Compress) k = seen;
        if (j.tool == Tool::Xz && seen == codec::Kind::Lzma) k = seen;
        // zcat -f / gzip -cdf: data that isn't compressed is copied as is.
        if (j.force && j.to_stdout && seen != k && !(j.tool == Tool::Xz && seen == codec::Kind::Lzma)) k = codec::Kind::None;
        r.found = k;
        f = codec::decoder(k, counted);
    } else {
        f = codec::encoder(kind_of(j.tool), j.level, counted, gz_name, gz_mtime, j.extreme);
    }
    if (!f->err.empty()) { r.ok = false; r.err = f->err; return r; }
    for (;;) {
        if (!c.alive()) { r.ok = false; r.err = "interrupted"; return r; }
        if (n == 0) break;
        r.in += n;
        if (!f->feed(buf.data(), n)) { r.ok = false; r.err = f->err; return r; }
        n = src.read(buf.data(), buf.size());
    }
    if (!f->finish()) { r.ok = false; r.err = f->err; return r; }
    r.garbage = f->garbage;
    r.orig_name = j.decompress ? f->orig_name : gz_name;
    r.orig_mtime = f->orig_mtime;
    return r;
}

// The tool's message for a failed decompression.
void report_error(Cmd& c, Job& j, const std::string& in_name, const std::string& out_name, const std::string& e) {
    std::string p = j.prog;
    if (e == "interrupted" || e == "write error" || e.find("not built into") != std::string::npos) {
        c.err += p + ": " + in_name + ": " + e + "\n";
        worst(j, 1);
        return;
    }
    switch (j.tool) {
        case Tool::Gzip:
            c.err += "\ngzip: " + in_name + ": " + e + "\n";
            worst(j, 1);
            break;
        case Tool::Bzip2:
            if (e == "not a bzip2 file") c.err += j.prog + ": " + in_name + " is not a bzip2 file.\n";
            else if (e == "unexpected end of file")
                c.err += "\nbzip2: Compressed file ends unexpectedly;\n\tperhaps it is corrupted?  *Possible* reason follows.\n"
                         "bzip2: Success\n\tInput file = " + in_name + ", output file = " + out_name + "\n\n"
                         "It is possible that the compressed file(s) have become corrupted.\n"
                         "You can use the -tvv option to test integrity of such files.\n\n"
                         "You can use the `bzip2recover' program to attempt to recover\n"
                         "data from undamaged sections of corrupted files.\n\n";
            else
                c.err += "\nbzip2: Data integrity error when decompressing.\n\tInput file = " + in_name + ", output file = " + out_name + "\n\n"
                         "It is possible that the compressed file(s) have become corrupted.\n"
                         "You can use the -tvv option to test integrity of such files.\n\n"
                         "You can use the `bzip2recover' program to attempt to recover\n"
                         "data from undamaged sections of corrupted files.\n\n";
            worst(j, 2);
            break;
        case Tool::Xz: case Tool::Lzma:
            c.err += j.prog + ": " + in_name + ": " + e + "\n";
            worst(j, 1);
            break;
        case Tool::Zstd:
            if (e == "premature end") c.err += "zstd: " + in_name + ": Read error (39) : premature end \n";
            else c.err += "zstd: " + in_name + ": " + e + " \n";
            worst(j, 1);
            break;
    }
}

void report_garbage(Cmd& c, Job& j, const std::string& in_name) {
    if (j.tool == Tool::Gzip) {
        if (!j.quiet) c.err += "\ngzip: " + in_name + ": decompression OK, trailing garbage ignored\n";
        worst(j, 2);
    } else if (j.tool == Tool::Bzip2) {
        if (!j.quiet) c.err += j.prog + ": " + in_name + ": trailing garbage after EOF ignored\n";
    }
}

// What -v says once a file is done.
void report_verbose(Cmd& c, Job& j, const std::string& in_name, const std::string& out_name, const Result& r, bool replaced) {
    if (!j.verbose || j.quiet) return;
    uint64_t comp = j.decompress ? r.in : r.out, unc = j.decompress ? r.out : r.in;
    switch (j.tool) {
        case Tool::Gzip: {
            std::string line = in_name + ":\t";
            if (j.test) line += " OK";
            else {
                // gzip leaves its header and trailer out of the ratio.
                double overhead = 18.0 + (r.orig_name.empty() ? 0.0 : (double)r.orig_name.size() + 1);
                double ratio = unc ? 100.0 * ((double)unc - ((double)comp - overhead)) / (double)unc : 0.0;
                line += fmt("%5.1f%%", ratio);
                if (!out_name.empty()) line += std::string(" -- ") + (replaced ? "replaced with " : "created ") + out_name;
            }
            c.err += line + "\n";
            break;
        }
        case Tool::Bzip2: {
            std::string line = "  " + in_name + ": ";
            if (in_name.size() < j.longest) line.append(j.longest - in_name.size(), ' ');
            if (j.test) line += "ok";
            else if (j.decompress) line += "done";
            else if (!r.in || !r.out) line += "no data compressed.";
            else {
                char b[160];
                snprintf(b, sizeof b, "%6.3f:1, %6.3f bits/byte, %5.2f%% saved, %llu in, %llu out.", (double)r.in / (double)r.out,
                         8.0 * (double)r.out / (double)r.in, 100.0 * (1.0 - (double)r.out / (double)r.in), (unsigned long long)r.in,
                         (unsigned long long)r.out);
                line += b;
            }
            c.err += line + "\n";
            break;
        }
        case Tool::Xz: case Tool::Lzma:
            c.err += in_name + ": " + xz_nice(comp) + " / " + xz_nice(unc) + " " + xz_ratio(comp, unc) + "\n";
            break;
        case Tool::Zstd: break;   // zstd reports without -v (see run_file)
    }
}

// gzip -l: sizes from the trailer, the name from the file's own name.
void gzip_list(Cmd& c, Job& j, const std::string& display, const std::string& data, int64_t file_mtime) {
    const unsigned char* p = (const unsigned char*)data.data();
    if (data.size() < 18 || p[0] != 0x1f || p[1] != 0x8b) {
        c.err += "\ngzip: " + display + ": not in gzip format\n";
        worst(j, 1);
        return;
    }
    // Header length: fixed 10 bytes, then the optional fields.
    size_t h = 10;
    int flg = p[3];
    std::string stored;
    if (flg & 4 && h + 2 <= data.size()) h += 2 + (size_t)(p[h] | p[h + 1] << 8);
    if (flg & 8) { size_t s = h; while (h < data.size() && p[h]) h++; stored.assign(data, s, h - s); h++; }
    if (flg & 16) { while (h < data.size() && p[h]) h++; h++; }
    if (flg & 2) h += 2;
    uint64_t comp = data.size();
    uint32_t crc = (uint32_t)p[comp - 8] | (uint32_t)p[comp - 7] << 8 | (uint32_t)p[comp - 6] << 16 | (uint32_t)p[comp - 5] << 24;
    uint64_t unc = (uint32_t)p[comp - 4] | (uint32_t)p[comp - 3] << 8 | (uint32_t)p[comp - 2] << 16 | (uint32_t)p[comp - 1] << 24;
    int64_t mtime = (int64_t)((uint32_t)p[4] | (uint32_t)p[5] << 8 | (uint32_t)p[6] << 16 | (uint32_t)p[7] << 24);
    if (!mtime) mtime = file_mtime;
    uint64_t overhead = h + 8;
    std::string name = display;
    if (j.name && !stored.empty()) name = stored;
    else if (display == "stdin") name = "stdout";
    else {
        for (auto& s : suffixes(j))
            if (ends_with(name, s.first) && name.size() > s.first.size()) { name = name.substr(0, name.size() - s.first.size()) + s.second; break; }
    }
    if (!j.list_header) {
        j.list_header = true;
        if (j.verbose) c.out += "method  crc     date  time  ";
        if (!j.quiet) c.out += "         compressed        uncompressed  ratio uncompressed_name\n";
    }
    char b[256];
    if (j.verbose) {
        struct tm tm;
        int off;
        broken_down(mtime, false, tm, off);
        static const char* mon[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        snprintf(b, sizeof b, "%5s %08x %s%3d %02d:%02d ", p[2] == 8 ? "defla" : "", crc, mon[tm.tm_mon], tm.tm_mday, tm.tm_hour, tm.tm_min);
        c.out += b;
    }
    double ratio = unc ? 100.0 * ((double)unc - ((double)comp - (double)overhead)) / (double)unc : 0.0;
    snprintf(b, sizeof b, "%19llu %19llu %5.1f%% ", (unsigned long long)comp, (unsigned long long)unc, ratio);
    c.out += b + name + "\n";
    j.tot_c += comp;
    j.tot_u += unc;
    j.last_overhead = overhead;
    j.listed++;
}

void xz_list(Cmd& c, Job& j, const std::string& display, const std::string& data) {
    codec::XzInfo info;
    std::string e;
    if (!codec::xz_info(data, info, e)) {
        c.err += j.prog + ": " + display + ": " + e + "\n";
        worst(j, 1);
        return;
    }
    static const char* names[16] = {"None", "CRC32", "Unknown-2", "Unknown-3", "CRC64", "Unknown-5", "Unknown-6", "Unknown-7",
                                    "Unknown-8", "Unknown-9", "SHA-256", "Unknown-11", "Unknown-12", "Unknown-13", "Unknown-14", "Unknown-15"};
    std::string checks;
    for (int i = 0; i < 16; i++)
        if (info.checks & (1u << i)) checks += (checks.empty() ? "" : ",") + std::string(names[i]);
    if (!j.list_header) {
        j.list_header = true;
        c.out += "Strms  Blocks   Compressed Uncompressed  Ratio  Check   Filename\n";
    }
    std::string ratio = info.uncompressed ? fmt("%.3f", (double)info.file_size / (double)info.uncompressed) : "---";
    if (info.uncompressed && (double)info.file_size / (double)info.uncompressed > 9.999) ratio = "---";
    char b[512];
    snprintf(b, sizeof b, "%5llu %7llu  %11s  %11s  %5s  %-7s %s\n", (unsigned long long)info.streams, (unsigned long long)info.blocks,
             xz_nice(info.file_size).c_str(), xz_nice(info.uncompressed).c_str(), ratio.c_str(), checks.c_str(), display.c_str());
    c.out += b;
    j.listed++;
    j.tot_c += info.file_size;
    j.tot_u += info.uncompressed;
    j.last_overhead += info.streams;   // xz totals: streams
    j.tot_blocks += info.blocks;
    j.tot_checks |= info.checks;
}

// One file (or stdin when name is "-").
void run_file(Cmd& c, Job& j, const std::string& name) {
    std::string p = j.prog;
    bool from_stdin = name == "-";
    std::string display = from_stdin ? (j.tool == Tool::Gzip ? "stdin" : j.tool == Tool::Zstd ? "*stdin*" : "(stdin)") : name;
    std::string vpath;
    vfs::Stat st;
    if (!from_stdin) {
        vpath = c.path(name);
        st = vfs::stat(vpath);
        if (!st.exists) {
            if (j.tool == Tool::Bzip2) c.err += j.prog + ": Can't open input file " + name + ": No such file or directory.\n";
            else c.err += p + ": " + name + ": No such file or directory\n";
            worst(j, 1);
            return;
        }
        if (st.is_dir) {
            if (j.recursive && (j.tool == Tool::Gzip || j.tool == Tool::Zstd)) {
                std::vector<vfs::Entry> es;
                vfs::list_dir(vpath, es);
                std::sort(es.begin(), es.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
                for (auto& e : es) run_file(c, j, (ends_with(name, "/") ? name : name + "/") + e.name);
                return;
            }
            switch (j.tool) {
                case Tool::Gzip: if (!j.quiet) c.err += "gzip: " + name + " is a directory -- ignored\n"; worst(j, 2); break;
                case Tool::Bzip2: c.err += j.prog + ": Input file " + name + " is a directory.\n"; worst(j, 1); break;
                case Tool::Zstd: c.err += "zstd: " + name + " is a directory -- ignored \n"; worst(j, 1); break;
                default: c.err += j.prog + ": " + name + ": Is a directory, skipping\n"; worst(j, 2); break;
            }
            return;
        }
    }
    // -l reads the whole file: the sizes are at its end.
    if (j.list) {
        std::string data;
        if (from_stdin) data = *c.in;
        else if (!vfs::read_file(vpath, data, 1u << 30)) { c.err += p + ": " + name + ": " + vfs::errno_string() + "\n"; worst(j, 1); return; }
        if (j.tool == Tool::Gzip) gzip_list(c, j, display, data, st.mtime);
        else if (j.tool == Tool::Xz || j.tool == Tool::Lzma) xz_list(c, j, display, data);
        else { c.err += p + ": --list is not supported for " + p + " files\n"; worst(j, 1); }
        return;
    }
    // Where the output goes.
    bool stdout_out = j.to_stdout || from_stdin || j.test;
    std::string out_name, out_vpath;
    if (!stdout_out || !j.out_file.empty()) {
        if (!j.out_file.empty()) out_name = j.out_file;
        else if (!j.decompress) {
            std::string suf = default_suffix(j);
            for (auto& s : suffixes(j)) {
                if (j.tool == Tool::Gzip && (s.first == "-z" || s.first == "_z" || s.first == "-gz")) continue;
                if (!ends_with(name, s.first)) continue;
                if (j.force && j.tool == Tool::Gzip) continue;
                switch (j.tool) {
                    case Tool::Gzip:
                        if (j.verbose || (!j.recursive && !j.quiet)) c.err += "gzip: " + name + " already has " + s.first + " suffix -- unchanged\n";
                        break;
                    case Tool::Bzip2: c.err += j.prog + ": Input file " + name + " already has " + s.first + " suffix.\n"; worst(j, 1); break;
                    case Tool::Zstd: c.err += "zstd: " + name + " already has " + s.first + " suffix -- ignored \n"; break;
                    default: c.err += j.prog + ": " + name + ": File already has '" + s.first + "' suffix, skipping\n"; worst(j, 2); break;
                }
                return;
            }
            out_name = name + suf;
        } else {
            for (auto& s : suffixes(j)) {
                if (ends_with(name, s.first) && name.size() > s.first.size() && name[name.size() - s.first.size() - 1] != '/') {
                    out_name = name.substr(0, name.size() - s.first.size()) + s.second;
                    break;
                }
            }
            if (out_name.empty()) {
                switch (j.tool) {
                    case Tool::Gzip: if (!j.quiet) c.err += "gzip: " + name + ": unknown suffix -- ignored\n"; worst(j, 2); return;
                    case Tool::Bzip2: c.err += j.prog + ": Can't guess original name for " + name + " -- using " + name + ".out\n"; out_name = name + ".out"; break;
                    case Tool::Zstd:
                        c.err += "zstd: " + name + ": unknown suffix (.zst/.tzst expected). Can't derive the output file name. Specify it with -o dstFileName. Ignoring.\n";
                        worst(j, 1);
                        return;
                    default: {
                        // xz looks at the data first: not xz at all is the bigger problem.
                        char head[16] = {0};
                        size_t got = 0;
                        if (FILE* pf = fopen(vfs::real(vpath).c_str(), "rb")) { got = fread(head, 1, sizeof head, pf); fclose(pf); }
                        codec::Kind k = codec::sniff(head, got);
                        if (k != codec::Kind::Xz && k != codec::Kind::Lzma) c.err += j.prog + ": " + name + ": File format not recognized\n", worst(j, 1);
                        else c.err += j.prog + ": " + name + ": Filename has an unknown suffix, skipping\n", worst(j, 2);
                        return;
                    }
                }
            }
        }
        out_vpath = c.path(out_name);
        if (vfs::exists(out_vpath) && !j.force) {
            switch (j.tool) {
                case Tool::Gzip: c.err += "gzip: " + out_name + " already exists;\tnot overwritten\n"; worst(j, 2); break;
                case Tool::Bzip2: c.err += j.prog + ": Output file " + out_name + " already exists.\n"; worst(j, 1); break;
                case Tool::Zstd: c.err += "zstd: " + out_name + " already exists; not overwritten  \n"; worst(j, 1); break;
                default: c.err += j.prog + ": " + out_name + ": File exists\n"; worst(j, 1); break;
            }
            return;
        }
        std::string why;
        if (!vfs::writable(out_vpath, &why)) { c.err += p + ": " + out_name + ": " + why + "\n"; worst(j, 1); return; }
        stdout_out = false;
    }
    if (stdout_out && !j.test && !j.decompress && c.tty && !j.force) {
        if (j.tool == Tool::Gzip) c.err += "gzip: compressed data not written to a terminal. Use -f to force compression.\nFor help, type: gzip -h\n";
        else if (j.tool == Tool::Bzip2) c.err += j.prog + ": I won't write compressed data to a terminal.\nbzip2: For help, type: `bzip2 --help'.\n";
        else if (j.tool == Tool::Zstd) c.err += "zstd: stdout is a console, aborting \n";
        else c.err += j.prog + ": Compressed data cannot be written to a terminal\n";
        worst(j, 1);
        return;
    }
    // Run.
    Source src;
    if (from_stdin) src.s = c.in;
    else {
        src.f = fopen(vfs::real(vpath).c_str(), "rb");
        if (!src.f) { c.err += p + ": " + name + ": " + vfs::errno_string() + "\n"; worst(j, 1); return; }
    }
    FILE* of = nullptr;
    if (!out_vpath.empty()) {
        c.before_write(out_vpath);
        of = fopen(vfs::real(out_vpath).c_str(), "wb");
        if (!of) {
            if (src.f) fclose(src.f);
            c.err += p + ": " + out_name + ": " + vfs::errno_string() + "\n";
            worst(j, 1);
            return;
        }
    }
    bool too_big = false;
    codec::Sink sink = [&](const char* d, size_t n) {
        if (j.test) return true;
        if (of) return fwrite(d, 1, n, of) == n;
        std::string& o = c.out;
        if (o.size() + n > (512u << 20)) { too_big = true; return false; }
        o.append(d, n);
        return true;
    };
    std::string gz_name;
    int64_t gz_mtime = 0;
    if (j.tool == Tool::Gzip && !j.decompress && !from_stdin && !j.no_name) {
        gz_name = vfs::basename(name);
        gz_mtime = st.mtime;
    }
    Result r = run_codec(c, j, src, sink, gz_name, gz_mtime);
    if (src.f) fclose(src.f);
    if (of) {
        if (fclose(of) != 0 && r.ok) { r.ok = false; r.err = "write error"; }
        vfs::written(out_vpath);
    }
    if (too_big) r.err = "output too large for a pipe; write it to a file";
    if (!r.ok) {
        if (of) vfs::remove_file(out_vpath);
        report_error(c, j, from_stdin && j.tool == Tool::Bzip2 ? "(stdin)" : display, of ? out_name : "(stdout)", r.err);
        return;
    }
    if (r.garbage) report_garbage(c, j, display);
    // The output keeps the input's time (gzip -N: the time it stored).
    if (of) {
        int64_t t = st.mtime;
        if (j.decompress && j.name && r.orig_mtime) t = r.orig_mtime;
        if (t) vfs::set_mtime(out_vpath, t);
        if (j.decompress && j.name && !r.orig_name.empty() && j.out_file.empty()) {
            std::string named = vfs::join(vfs::dirname(out_vpath), vfs::basename(r.orig_name));
            if (named != out_vpath) {
                c.before_write(named);
                vfs::rename(out_vpath, named);
                out_name = vfs::join(vfs::dirname(out_name), vfs::basename(r.orig_name));
                if (out_name.rfind("./", 0) == 0 && name.rfind("./", 0) != 0) out_name = out_name.substr(2);
            }
        }
    }
    bool remove_input = of && !from_stdin && (j.tool == Tool::Zstd ? j.rm : !j.keep);
    if (remove_input) {
        c.before_write(vpath);
        vfs::remove_file(vpath);
    }
    if (j.tool == Tool::Zstd && !j.quiet && !j.test && (j.verbose || !stdout_out)) {
        char b[512];
        if (j.decompress) snprintf(b, sizeof b, "%-20s: %llu bytes \n", display.c_str(), (unsigned long long)r.out);
        else
            snprintf(b, sizeof b, "%-20s:%6.2f%%   (%6s => %6s, %s) \n", display.c_str(), r.in ? 100.0 * (double)r.out / (double)r.in : 0.0,
                     zstd_hr(r.in).c_str(), zstd_hr(r.out).c_str(), of ? out_name.c_str() : "/*stdout*\\");
        c.err += b;
    }
    report_verbose(c, j, display, of ? out_name : "", r, remove_input);
}

int run(Cmd& c, Job& j) {
    if (!codec::available(kind_of(j.tool))) return c.fail(std::string(codec::name(kind_of(j.tool))) + " is not built into this build");
    if (j.files.empty()) j.files.push_back("-");
    for (auto& f : j.files) j.longest = std::max(j.longest, f.size());
    for (auto& f : j.files) {
        if (!c.alive()) break;
        run_file(c, j, f);
    }
    if (j.list && j.listed > 1) {
        char b[256];
        if (j.tool == Tool::Gzip) {
            double ratio = j.tot_u ? 100.0 * ((double)j.tot_u - ((double)j.tot_c - (double)j.last_overhead)) / (double)j.tot_u : 0.0;
            snprintf(b, sizeof b, "%19llu %19llu %5.1f%% (totals)\n", (unsigned long long)j.tot_c, (unsigned long long)j.tot_u, ratio);
            if (j.verbose) c.out += std::string(28, ' ');
            c.out += b;
        } else {
            std::string ratio = j.tot_u ? fmt("%.3f", (double)j.tot_c / (double)j.tot_u) : "---";
            c.out += std::string(79, '-') + "\n";
            static const char* names[16] = {"None", "CRC32", "Unknown-2", "Unknown-3", "CRC64", "Unknown-5", "Unknown-6", "Unknown-7",
                                            "Unknown-8", "Unknown-9", "SHA-256", "Unknown-11", "Unknown-12", "Unknown-13", "Unknown-14", "Unknown-15"};
            std::string checks;
            for (int i = 0; i < 16; i++)
                if (j.tot_checks & (1u << i)) checks += (checks.empty() ? "" : ",") + std::string(names[i]);
            snprintf(b, sizeof b, "%5llu %7llu  %11s  %11s  %5s  %-7s %d files\n", (unsigned long long)j.last_overhead,
                     (unsigned long long)j.tot_blocks, xz_nice(j.tot_c).c_str(), xz_nice(j.tot_u).c_str(), ratio.c_str(), checks.c_str(), j.listed);
            c.out += b;
        }
    }
    return j.status;
}

int usage(Cmd& c, Job& j, const std::string& bad) {
    std::string p = c.args[0];
    if (j.tool == Tool::Bzip2) c.err += p + ": Bad flag `" + bad + "'\n";
    else c.err += p + ": invalid option -- '" + bad + "'\n";
    c.err += "Try `" + p + " --help' for more information.\n";
    return j.tool == Tool::Bzip2 ? 1 : j.tool == Tool::Gzip ? 1 : 1;
}

// Options shared by the five tools; each ignores what it doesn't have.
int compress_cmd(Cmd& c, Tool tool, bool decompress, bool to_stdout) {
    Job j;
    j.tool = tool;
    j.prog = tool == Tool::Gzip ? "gzip" : tool == Tool::Zstd ? "zstd" : vfs::basename(c.args[0]);
    j.decompress = decompress;
    j.to_stdout = to_stdout;
    bool end = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (end || a == "-" || a.empty() || a[0] != '-') { j.files.push_back(a); continue; }
        if (a == "--") { end = true; continue; }
        if (a[1] == '-') {
            std::string k = a.substr(2), v;
            size_t eq = k.find('=');
            bool has_v = eq != std::string::npos;
            if (has_v) { v = k.substr(eq + 1); k = k.substr(0, eq); }
            auto value = [&]() {
                if (!has_v && i + 1 < c.args.size()) v = c.args[++i];
                return v;
            };
            if (k == "stdout" || k == "to-stdout") j.to_stdout = true;
            else if (k == "decompress" || k == "uncompress") j.decompress = true;
            else if (k == "compress") j.decompress = false;
            else if (k == "keep") j.keep = true;
            else if (k == "force") j.force = true;
            else if (k == "test") { j.test = true; j.decompress = true; }
            else if (k == "list") { j.list = true; j.decompress = true; }
            else if (k == "quiet" || k == "silent") j.quiet = true;
            else if (k == "verbose") j.verbose++;
            else if (k == "recursive") j.recursive = true;
            else if (k == "name") j.name = true;
            else if (k == "no-name") j.no_name = true;
            else if (k == "best") j.level = 9;
            else if (k == "fast") j.level = tool == Tool::Zstd ? (has_v ? -atoi(v.c_str()) : -1) : 1;
            else if (k == "suffix") j.suffix = value();
            else if (k == "extreme") j.extreme = true;
            else if (k == "rm") j.rm = true;
            else if (k == "no-progress" || k == "rsyncable" || k == "synchronous" || k == "small" || k == "ultra" || k == "long" ||
                     k == "no-check" || k == "single-thread" || k == "no-sparse" || k == "sparse" || k == "progress")
                ;
            else if (k == "format") {
                std::string f = value();
                if (f == "lzma" || f == "alone") j.tool = Tool::Lzma;
                else if (f == "xz" || f == "auto") j.tool = tool == Tool::Lzma && f == "auto" ? Tool::Xz : Tool::Xz;
                else return c.fail("Unsupported file format: " + f, 1);
            } else if (k == "threads" || k == "memlimit" || k == "memlimit-compress" || k == "memlimit-decompress" || k == "check" ||
                       k == "block-size" || k == "output") {
                std::string vv = value();
                if (k == "output") j.out_file = vv;
            } else if (k == "help") {
                c.out += "usage: " + c.args[0] + " [-cdfklqrtv19] [FILE...]   (see `help " + c.args[0] + "`)\n";
                return 0;
            } else if (k == "version") {
                c.out += c.args[0] + " (nxsh, works like " + prog(tool) + ")\n";
                return 0;
            } else {
                c.err += c.args[0] + ": unrecognized option '" + a + "'\n";
                return 1;
            }
            continue;
        }
        for (size_t k = 1; k < a.size(); k++) {
            char ch = a[k];
            if (isdigit((unsigned char)ch)) {
                size_t e = k;
                while (e < a.size() && isdigit((unsigned char)a[e])) e++;
                j.level = atoi(a.substr(k, e - k).c_str());
                k = e - 1;
                continue;
            }
            switch (ch) {
                case 'c': j.to_stdout = true; break;
                case 'd': j.decompress = true; break;
                case 'z': j.decompress = false; break;
                case 'k': j.keep = true; break;
                case 'f': j.force = true; break;
                case 't': j.test = true; j.decompress = true; break;
                case 'l': j.list = true; j.decompress = true; break;
                case 'q': j.quiet = true; break;
                case 'v': j.verbose++; break;
                case 'r': j.recursive = true; break;
                case 'n': j.no_name = true; break;
                case 'N': j.name = true; break;
                case 'e': j.extreme = true; break;
                case 's': case 'L': break;
                case 'V': c.out += c.args[0] + " (nxsh, works like " + prog(tool) + ")\n"; return 0;
                case 'h': c.out += "usage: " + c.args[0] + " [-cdfklqrtv19] [FILE...]   (see `help " + c.args[0] + "`)\n"; return 0;
                case 'S': case 'T': case 'F': case 'C': case 'M': case 'o': case 'D': case 'B': {
                    std::string v = a.substr(k + 1);
                    if (v.empty() && i + 1 < c.args.size()) v = c.args[++i];
                    if (ch == 'S') j.suffix = v;
                    if (ch == 'o') j.out_file = v;
                    if (ch == 'F') {
                        if (v == "lzma" || v == "alone") j.tool = Tool::Lzma;
                        else if (v == "xz" || v == "auto") j.tool = Tool::Xz;
                        else return c.fail("Unsupported file format: " + v, 1);
                    }
                    k = a.size();
                    break;
                }
                default: return usage(c, j, std::string(1, ch));
            }
        }
    }
    if (j.tool == Tool::Zstd && !j.out_file.empty() && j.files.size() > 1) return c.fail("-o can only be used with one input file", 1);
    if (j.tool == Tool::Gzip && j.level != codec::kDefault && (j.level < 1 || j.level > 9)) return usage(c, j, std::to_string(j.level));
    return run(c, j);
}

int c_gzip(Cmd& c) { return compress_cmd(c, Tool::Gzip, false, false); }
int c_gunzip(Cmd& c) { return compress_cmd(c, Tool::Gzip, true, false); }
int c_zcat(Cmd& c) { return compress_cmd(c, Tool::Gzip, true, true); }
int c_bzip2(Cmd& c) { return compress_cmd(c, Tool::Bzip2, false, false); }
int c_bunzip2(Cmd& c) { return compress_cmd(c, Tool::Bzip2, true, false); }
int c_bzcat(Cmd& c) { return compress_cmd(c, Tool::Bzip2, true, true); }
int c_xz(Cmd& c) { return compress_cmd(c, Tool::Xz, false, false); }
int c_unxz(Cmd& c) { return compress_cmd(c, Tool::Xz, true, false); }
int c_xzcat(Cmd& c) { return compress_cmd(c, Tool::Xz, true, true); }
int c_lzma(Cmd& c) { return compress_cmd(c, Tool::Lzma, false, false); }
int c_unlzma(Cmd& c) { return compress_cmd(c, Tool::Lzma, true, false); }
int c_lzcat(Cmd& c) { return compress_cmd(c, Tool::Lzma, true, true); }
int c_zstd(Cmd& c) { return compress_cmd(c, Tool::Zstd, false, false); }
int c_unzstd(Cmd& c) { return compress_cmd(c, Tool::Zstd, true, false); }
int c_zstdcat(Cmd& c) { return compress_cmd(c, Tool::Zstd, true, true); }

}  // namespace

void compress_builtins(std::map<std::string, Builtin>& m) {
    m["gzip"] = c_gzip;
    m["gunzip"] = c_gunzip;
    m["zcat"] = c_zcat;
    m["bzip2"] = c_bzip2;
    m["bunzip2"] = c_bunzip2;
    m["bzcat"] = c_bzcat;
    m["xz"] = c_xz;
    m["unxz"] = c_unxz;
    m["xzcat"] = c_xzcat;
    m["lzma"] = c_lzma;
    m["unlzma"] = c_unlzma;
    m["lzcat"] = c_lzcat;
    m["zstd"] = c_zstd;
    m["unzstd"] = c_unzstd;
    m["zstdcat"] = c_zstdcat;
}

void compress_help(std::map<std::string, std::string>& h) {
    h["gzip"] = "gzip [-cdfklnNqrtv19] [-S SUF] [FILE...]   compress to FILE.gz (gunzip, zcat: the reverse; .Z too)";
    h["gunzip"] = "gunzip [-cfklNqrtv] [FILE...]   gzip -d";
    h["zcat"] = "zcat [-f] [FILE...]   gzip -dc";
    h["bzip2"] = "bzip2 [-cdzkfqtv19] [FILE...]   compress to FILE.bz2 (bunzip2, bzcat)";
    h["bunzip2"] = "bunzip2 [-ckfqtv] [FILE...]   bzip2 -d";
    h["bzcat"] = "bzcat [FILE...]   bzip2 -dc";
    h["xz"] = "xz [-zdtlkfcqve09] [-F xz|lzma] [FILE...]   compress to FILE.xz (unxz, xzcat, lzma, unlzma, lzcat)";
    h["unxz"] = "unxz [-ckfqtv] [FILE...]   xz -d";
    h["xzcat"] = "xzcat [FILE...]   xz -dc";
    h["lzma"] = "lzma [-dkfcqv09] [FILE...]   xz --format=lzma";
    h["unlzma"] = "unlzma [FILE...]   xz -d --format=lzma";
    h["lzcat"] = "lzcat [FILE...]   xz -dc --format=lzma";
    h["zstd"] = "zstd [-#] [-dcfkqvt] [--rm] [-o FILE] [FILE...]   compress to FILE.zst, keeping FILE (unzstd, zstdcat)";
    h["unzstd"] = "unzstd [-cfkqv] [-o FILE] [FILE...]   zstd -d";
    h["zstdcat"] = "zstdcat [FILE...]   zstd -dc";
}

}  // namespace oc::nxsh
