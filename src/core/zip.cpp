// zip.cpp — see zip.hpp. Reads the central directory (with ZIP64 sizes) and
// inflates raw deflate streams with zlib.
#include "zip.hpp"

#include <zlib.h>
#ifndef OCNX_AGENTD
#include <brotli/decode.h>
#endif

#include <cstdio>
#include <cstring>

#include "codec.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::zip {

static uint16_t rd16(const unsigned char* p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const unsigned char* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const unsigned char* p) { return (uint64_t)rd32(p) | (uint64_t)rd32(p + 4) << 32; }

Reader::~Reader() { close(); }

void Reader::close() {
    if (f_) fclose((FILE*)f_);
    f_ = nullptr;
}

static bool fail(std::string* err, const std::string& msg) {
    if (err) *err = msg;
    return false;
}

std::string sanitize_entry_path(const std::string& name) {
    std::string n = replace_all(name, "\\", "/");
    std::vector<std::string> parts;
    for (auto& seg : split(n, '/', false)) {
        if (seg == "." || seg == "..") continue;
        if (seg.find(':') != std::string::npos) continue;
        parts.push_back(seg);
    }
    return join(parts, "/");
}

bool Reader::open(const std::string& vpath, std::string* err) {
    FILE* f = fopen(vfs::real(vpath).c_str(), "rb");
    if (!f) return fail(err, "cannot open " + vpath + ": " + vfs::errno_string());
    f_ = f;
    if (fseeko(f, 0, SEEK_END) != 0) return fail(err, "seek failed");
    int64_t size = (int64_t)ftello(f);
    if (size < 22) return fail(err, "not a zip file");
    // End of central directory: within the last 64 KiB + 22 bytes.
    int64_t tail = size < 65557 ? size : 65557;
    std::vector<unsigned char> buf((size_t)tail);
    fseeko(f, size - tail, SEEK_SET);
    if (fread(buf.data(), 1, buf.size(), f) != buf.size()) return fail(err, "read failed");
    int64_t eocd = -1;
    for (int64_t i = tail - 22; i >= 0; i--) {
        if (rd32(&buf[(size_t)i]) == 0x06054b50) { eocd = i; break; }
    }
    if (eocd < 0) return fail(err, "not a zip file (no end of central directory)");
    const unsigned char* e = &buf[(size_t)eocd];
    uint64_t count = rd16(e + 10);
    uint64_t cd_size = rd32(e + 12);
    uint64_t cd_off = rd32(e + 16);
    uint16_t comment_len = rd16(e + 20);
    if ((size_t)eocd + 22 + comment_len <= buf.size()) comment_.assign((const char*)e + 22, comment_len);
    // ZIP64 locator just before the EOCD.
    if ((count == 0xFFFF || cd_off == 0xFFFFFFFF) && eocd >= 20 && rd32(&buf[(size_t)eocd - 20]) == 0x07064b50) {
        uint64_t z64 = rd64(&buf[(size_t)eocd - 20 + 8]);
        unsigned char z[56];
        fseeko(f, (off_t)z64, SEEK_SET);
        if (fread(z, 1, 56, f) == 56 && rd32(z) == 0x06064b50) {
            count = rd64(z + 32);
            cd_size = rd64(z + 40);
            cd_off = rd64(z + 48);
        }
    }
    if (cd_size > 64ull << 20) return fail(err, "central directory too large");
    std::vector<unsigned char> cd((size_t)cd_size);
    fseeko(f, (off_t)cd_off, SEEK_SET);
    if (fread(cd.data(), 1, cd.size(), f) != cd.size()) return fail(err, "cannot read central directory");
    size_t p = 0;
    for (uint64_t i = 0; i < count; i++) {
        if (p + 46 > cd.size() || rd32(&cd[p]) != 0x02014b50) return fail(err, "corrupt central directory");
        Entry en;
        en.made_by = rd16(&cd[p + 4]);
        en.flags = rd16(&cd[p + 8]);
        en.method = rd16(&cd[p + 10]);
        en.dos_time = rd16(&cd[p + 12]);
        en.dos_date = rd16(&cd[p + 14]);
        en.attrs = rd32(&cd[p + 38]);
        en.crc = rd32(&cd[p + 16]);
        en.compressed = rd32(&cd[p + 20]);
        en.size = rd32(&cd[p + 24]);
        uint16_t nlen = rd16(&cd[p + 28]), xlen = rd16(&cd[p + 30]), clen = rd16(&cd[p + 32]);
        en.local_offset = rd32(&cd[p + 42]);
        en.internal = rd16(&cd[p + 36]);
        en.extra_len = xlen;
        if (p + 46 + nlen + xlen + clen > cd.size()) return fail(err, "corrupt central directory");
        en.name.assign((const char*)&cd[p + 46], nlen);
        // ZIP64 extra field.
        size_t x = p + 46 + nlen, xend = x + xlen;
        while (x + 4 <= xend) {
            uint16_t id = rd16(&cd[x]), len = rd16(&cd[x + 2]);
            if (id == 0x5455 && len >= 5 && (cd[x + 4] & 1)) en.mtime = (int64_t)(int32_t)rd32(&cd[x + 5]);
            if (id == 0x0001) {
                size_t q = x + 4;
                if (en.size == 0xFFFFFFFF && q + 8 <= x + 4 + len) { en.size = rd64(&cd[q]); q += 8; }
                if (en.compressed == 0xFFFFFFFF && q + 8 <= x + 4 + len) { en.compressed = rd64(&cd[q]); q += 8; }
                if (en.local_offset == 0xFFFFFFFF && q + 8 <= x + 4 + len) { en.local_offset = rd64(&cd[q]); q += 8; }
            }
            x += 4 + len;
        }
        en.name = replace_all(en.name, "\\", "/");
        en.is_dir = !en.name.empty() && en.name.back() == '/';
        entries_.push_back(std::move(en));
        p += 46 + nlen + xlen + clen;
    }
    return true;
}

bool Reader::data_offset(const Entry& e, uint64_t& off, std::string* err) {
    FILE* f = (FILE*)f_;
    unsigned char lh[30];
    fseeko(f, (off_t)e.local_offset, SEEK_SET);
    if (fread(lh, 1, 30, f) != 30 || rd32(lh) != 0x04034b50) return fail(err, "corrupt local header for " + e.name);
    off = e.local_offset + 30 + rd16(lh + 26) + rd16(lh + 28);
    return true;
}

// Streams an entry through `sink`.
static bool stream_entry(FILE* f, const Entry& e, uint64_t off, const std::function<bool(const char*, size_t)>& sink, std::string* err) {
    fseeko(f, (off_t)off, SEEK_SET);
    std::vector<char> in(128 * 1024), out(256 * 1024);
    uint64_t left = e.compressed;
    uint32_t crc = 0;
    if (e.method == 0) {
        while (left > 0) {
            size_t n = (size_t)(left < in.size() ? left : in.size());
            if (fread(in.data(), 1, n, f) != n) return fail(err, "truncated archive");
            crc = crc32_update(crc, in.data(), n);
            if (!sink(in.data(), n)) return fail(err, "write failed");
            left -= n;
        }
    } else if (e.method == 8) {
        z_stream zs;
        memset(&zs, 0, sizeof zs);
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return fail(err, "inflateInit failed");
        int zr = Z_OK;
        while (zr != Z_STREAM_END) {
            if (zs.avail_in == 0) {
                if (left == 0) { inflateEnd(&zs); return fail(err, "truncated deflate stream"); }
                size_t n = (size_t)(left < in.size() ? left : in.size());
                if (fread(in.data(), 1, n, f) != n) { inflateEnd(&zs); return fail(err, "truncated archive"); }
                left -= n;
                zs.next_in = (Bytef*)in.data();
                zs.avail_in = (uInt)n;
            }
            zs.next_out = (Bytef*)out.data();
            zs.avail_out = (uInt)out.size();
            zr = inflate(&zs, Z_NO_FLUSH);
            if (zr != Z_OK && zr != Z_STREAM_END) { inflateEnd(&zs); return fail(err, "corrupt deflate data in " + e.name); }
            size_t produced = out.size() - zs.avail_out;
            if (produced) {
                crc = crc32_update(crc, out.data(), produced);
                if (!sink(out.data(), produced)) { inflateEnd(&zs); return fail(err, "write failed"); }
            }
        }
        inflateEnd(&zs);
    } else if (e.method == 12 || e.method == 93 || e.method == 95) {
        codec::Kind k = e.method == 12 ? codec::Kind::Bzip2 : e.method == 93 ? codec::Kind::Zstd : codec::Kind::Xz;
        bool sink_failed = false;
        auto dec = codec::decoder(k, [&](const char* d, size_t n) {
            crc = crc32_update(crc, d, n);
            if (!sink(d, n)) { sink_failed = true; return false; }
            return true;
        });
        if (!dec->err.empty()) return fail(err, "unsupported compression method " + std::to_string(e.method) + " for " + e.name);
        while (left > 0) {
            size_t n = (size_t)(left < in.size() ? left : in.size());
            if (fread(in.data(), 1, n, f) != n) return fail(err, "truncated archive");
            left -= n;
            if (!dec->feed(in.data(), n)) return fail(err, sink_failed ? "write failed" : "corrupt data in " + e.name);
        }
        if (!dec->finish()) return fail(err, "corrupt data in " + e.name);
    } else {
        return fail(err, "unsupported compression method " + std::to_string(e.method) + " for " + e.name);
    }
    if (crc != e.crc) return fail(err, "CRC mismatch in " + e.name);
    return true;
}

bool Reader::stream(const Entry& e, const std::function<bool(const char*, size_t)>& sink, std::string* err) {
    if (e.flags & 1) return fail(err, "encrypted entries are not supported");
    uint64_t off;
    if (!data_offset(e, off, err)) return false;
    return stream_entry((FILE*)f_, e, off, sink, err);
}

uint64_t Reader::raw_size(const Entry& e) {
    uint64_t off = 0;
    if (!data_offset(e, off, nullptr)) return 0;
    uint64_t n = off - e.local_offset + e.compressed;
    if (e.flags & 8) {   // a data descriptor follows: 12 or 16 bytes (with its signature), 20/24 for ZIP64
        FILE* f = (FILE*)f_;
        unsigned char d[4];
        fseeko(f, (off_t)(off + e.compressed), SEEK_SET);
        bool sig = fread(d, 1, 4, f) == 4 && rd32(d) == 0x08074b50;
        n += (sig ? 4 : 0) + (e.size >= 0xFFFFFFFFull || e.compressed >= 0xFFFFFFFFull ? 20 : 12);
    }
    return n;
}

bool Reader::copy_raw(const Entry& e, const std::function<bool(const char*, size_t)>& sink, std::string* err) {
    FILE* f = (FILE*)f_;
    uint64_t left = raw_size(e);
    if (!left) return fail(err, "corrupt local header for " + e.name);
    fseeko(f, (off_t)e.local_offset, SEEK_SET);
    std::vector<char> buf(128 * 1024);
    while (left) {
        size_t n = (size_t)(left < buf.size() ? left : buf.size());
        if (fread(buf.data(), 1, n, f) != n) return fail(err, "truncated archive");
        if (!sink(buf.data(), n)) return fail(err, "write failed");
        left -= n;
    }
    return true;
}

bool Reader::read(const Entry& e, std::string& out, std::string* err) {
    out.clear();
    if (e.size > 256ull << 20) return fail(err, "entry too large");
    uint64_t off;
    if (!data_offset(e, off, err)) return false;
    out.reserve((size_t)e.size);
    return stream_entry((FILE*)f_, e, off, [&](const char* d, size_t n) { out.append(d, n); return true; }, err);
}

bool Reader::extract_to(const Entry& e, const std::string& vpath, std::string* err) {
    if (e.is_dir) return vfs::mkdirs(vpath, err);
    uint64_t off;
    if (!data_offset(e, off, err)) return false;
    std::string tmp = vpath + ".part";
    if (!vfs::mkdirs(vfs::dirname(vpath), err) || !vfs::writable(tmp, err)) return false;
    FILE* out = fopen(vfs::real(tmp).c_str(), "wb");
    if (!out) return fail(err, "cannot write " + vpath + ": " + vfs::errno_string());
    bool ok = stream_entry((FILE*)f_, e, off, [&](const char* d, size_t n) { return fwrite(d, 1, n, out) == n; }, err);
    if (fclose(out) != 0 && ok) { ok = false; if (err) *err = "write failed (SD card full?)"; }
    if (!ok) { vfs::remove_file(tmp); return false; }
    vfs::remove_file(vpath);
    return vfs::rename(tmp, vpath, err);
}

bool Reader::extract_all(const std::string& dest_dir, std::vector<std::string>* written,
                         const std::function<std::string(const Entry&)>& filter, std::string* err) {
    for (const auto& e : entries_) {
        std::string rel = filter ? filter(e) : sanitize_entry_path(e.name);
        if (rel.empty()) continue;
        std::string target = vfs::join(dest_dir, rel);
        if (e.is_dir) {
            if (!vfs::mkdirs(target, err)) return false;
            continue;
        }
        if (!extract_to(e, target, err)) return false;
        if (written) written->push_back(target);
    }
    return true;
}

// ─────────────────────────────── gzip ───────────────────────────────

bool gzip(std::string_view in, std::string& out) {
    z_stream zs{};
    if (deflateInit2(&zs, 9, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    out.resize(deflateBound(&zs, (uLong)in.size()) + 32);
    zs.next_in = (Bytef*)in.data();
    zs.avail_in = (uInt)in.size();
    zs.next_out = (Bytef*)&out[0];
    zs.avail_out = (uInt)out.size();
    int r = deflate(&zs, Z_FINISH);
    out.resize(zs.total_out);
    deflateEnd(&zs);
    return r == Z_STREAM_END;
}

bool unbrotli(std::string_view in, std::string& out, size_t max_out) {
#ifdef OCNX_AGENTD
    // The chat agent reads the copies the app unpacked for it (agentd/romfs).
    (void)in;
    (void)out;
    (void)max_out;
    return false;
#else
    BrotliDecoderState* d = BrotliDecoderCreateInstance(nullptr, nullptr, nullptr);
    if (!d) return false;
    out.clear();
    const uint8_t* ip = (const uint8_t*)in.data();
    size_t ai = in.size();
    BrotliDecoderResult r;
    do {
        char buf[64 * 1024];
        uint8_t* op = (uint8_t*)buf;
        size_t ao = sizeof buf;
        r = BrotliDecoderDecompressStream(d, &ai, &ip, &ao, &op, nullptr);
        out.append(buf, sizeof buf - ao);
        if (out.size() > max_out) r = BROTLI_DECODER_RESULT_ERROR;
    } while (r == BROTLI_DECODER_RESULT_NEEDS_MORE_OUTPUT);
    BrotliDecoderDestroyInstance(d);
    return r == BROTLI_DECODER_RESULT_SUCCESS && ai == 0;
#endif
}

bool read_bundled(const std::string& vpath, std::string& out, size_t max_out) {
    if (vfs::read_file(vpath, out, max_out)) return true;
    std::string packed;
    if (vfs::read_file(vpath + ".br", packed)) return unbrotli(packed, out, max_out);
    if (vfs::read_file(vpath + ".gz", packed)) return gunzip(packed, out, max_out);
    return false;
}

bool gunzip(std::string_view in, std::string& out, size_t max_out) {
    z_stream zs{};
    if (inflateInit2(&zs, 15 + 32) != Z_OK) return false;   // gzip or zlib header
    zs.next_in = (Bytef*)in.data();
    zs.avail_in = (uInt)in.size();
    out.clear();
    char buf[64 * 1024];
    int r;
    do {
        zs.next_out = (Bytef*)buf;
        zs.avail_out = sizeof buf;
        r = inflate(&zs, Z_NO_FLUSH);
        if (r != Z_OK && r != Z_STREAM_END) {
            inflateEnd(&zs);
            return false;
        }
        out.append(buf, sizeof buf - zs.avail_out);
        if (out.size() > max_out) {
            inflateEnd(&zs);
            return false;
        }
    } while (r != Z_STREAM_END && (zs.avail_in > 0 || zs.avail_out == 0));
    inflateEnd(&zs);
    return r == Z_STREAM_END;
}

}  // namespace oc::zip
