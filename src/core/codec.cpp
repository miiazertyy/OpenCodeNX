// codec.cpp — see codec.hpp. gzip and .Z are always built in (zlib, and a
// small LZW decoder); bzip2, xz/lzma and zstd come from their libraries when
// the build has them (OC_HAVE_BZ2, OC_HAVE_LZMA, OC_HAVE_ZSTD).
#include "codec.hpp"

#include <zlib.h>

#include <algorithm>
#include <cstring>
#include <vector>

#ifdef OC_HAVE_BZ2
#include <bzlib.h>
#endif
#ifdef OC_HAVE_LZMA
#include <lzma.h>
#endif
#ifdef OC_HAVE_ZSTD
#include <zstd.h>
#include <zstd_errors.h>
#endif

namespace oc::codec {

namespace {

constexpr size_t kChunk = 64 * 1024;

// Between two streams of a multi-stream file: decides from the next bytes
// whether another stream starts (its magic), only zeros follow, or garbage.
struct Between {
    std::string magic;
    std::string lead;
    enum { Undecided, Next, Zeros, Garbage } state = Undecided;
    // Takes bytes until it can decide; returns how many it took.
    size_t take(const char* p, size_t n) {
        size_t i = 0;
        while (i < n && state == Undecided) {
            lead.push_back(p[i++]);
            if (lead.size() <= magic.size() && memcmp(lead.data(), magic.data(), lead.size()) == 0) {
                if (lead.size() == magic.size()) state = Next;
                continue;
            }
            state = std::all_of(lead.begin(), lead.end(), [](char c) { return c == 0; }) ? Zeros : Garbage;
        }
        if (state == Zeros)
            for (; i < n; i++)
                if (p[i] != 0) { state = Garbage; break; }
        if (state == Garbage) i = n;
        return i;
    }
    // At the end of the input: a partial magic or other bytes are garbage.
    bool garbage_at_end() const {
        if (state == Garbage) return true;
        if (state == Undecided && !lead.empty())
            return !std::all_of(lead.begin(), lead.end(), [](char c) { return c == 0; });
        return false;
    }
};

class Identity : public Filter {
public:
    explicit Identity(Sink s) : out_(std::move(s)) {}
    bool feed(const char* p, size_t n) override {
        if (n && !out_(p, n)) { err = "write error"; return false; }
        return true;
    }
    bool finish() override { return true; }
private:
    Sink out_;
};

// ── gzip ──

class GzipEncoder : public Filter {
public:
    GzipEncoder(int level, Sink s, const std::string& name, int64_t mtime) : out_(std::move(s)), name_(name) {
        memset(&zs_, 0, sizeof zs_);
        ok_ = deflateInit2(&zs_, level >= 1 && level <= 9 ? level : 6, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK;
        if (!ok_) { err = "out of memory"; return; }
        memset(&hdr_, 0, sizeof hdr_);
        hdr_.os = 3;
        hdr_.time = (uLong)(mtime > 0 ? mtime : 0);
        if (!name_.empty()) hdr_.name = (Bytef*)name_.c_str();
        deflateSetHeader(&zs_, &hdr_);
    }
    ~GzipEncoder() override { if (ok_) deflateEnd(&zs_); }
    bool feed(const char* p, size_t n) override { return ok_ && run(p, n, Z_NO_FLUSH); }
    bool finish() override { return ok_ && run(nullptr, 0, Z_FINISH); }
private:
    bool run(const char* p, size_t n, int flush) {
        zs_.next_in = (Bytef*)p;
        zs_.avail_in = (uInt)n;
        char buf[kChunk];
        for (;;) {
            zs_.next_out = (Bytef*)buf;
            zs_.avail_out = sizeof buf;
            int r = deflate(&zs_, flush);
            size_t got = sizeof buf - zs_.avail_out;
            if (got && !out_(buf, got)) { err = "write error"; return false; }
            if (r == Z_STREAM_END) return true;
            if (r != Z_OK && r != Z_BUF_ERROR) { err = "compression failed"; return false; }
            if (flush == Z_NO_FLUSH && zs_.avail_in == 0 && zs_.avail_out != 0) return true;
        }
    }
    z_stream zs_;
    gz_header hdr_;
    Sink out_;
    std::string name_;
    bool ok_ = false;
};

class GzipDecoder : public Filter {
public:
    explicit GzipDecoder(Sink s) : out_(std::move(s)) {
        memset(&zs_, 0, sizeof zs_);
        between_.magic = "\x1f\x8b";
        ok_ = inflateInit2(&zs_, 15 + 16) == Z_OK;
        if (!ok_) { err = "out of memory"; return; }
        arm_header();
    }
    ~GzipDecoder() override { if (ok_) inflateEnd(&zs_); }
    bool feed(const char* p, size_t n) override {
        if (!ok_) return false;
        while (n) {
            if (in_stream_) {
                size_t used = 0;
                if (!inflate_some(p, n, used)) return false;
                p += used;
                n -= used;
                continue;
            }
            size_t used = between_.take(p, n);
            p += used;
            n -= used;
            if (between_.state == Between::Next) {
                inflateReset(&zs_);
                arm_header();
                in_stream_ = true;
                std::string lead = between_.lead;
                between_ = Between{};
                between_.magic = "\x1f\x8b";
                size_t u = 0;
                if (!inflate_some(lead.data(), lead.size(), u)) return false;
            }
        }
        return true;
    }
    bool finish() override {
        if (!ok_) return false;
        if (in_stream_) {
            // Flush what zlib still holds, then the stream must have ended.
            size_t u = 0;
            if (!inflate_some(nullptr, 0, u)) return false;
            if (in_stream_) { err = "unexpected end of file"; return false; }
        }
        if (between_.garbage_at_end()) garbage = true;
        return true;
    }
private:
    void arm_header() {
        memset(&hdr_, 0, sizeof hdr_);
        name_buf_[0] = 0;
        hdr_.name = (Bytef*)name_buf_;
        hdr_.name_max = sizeof name_buf_ - 1;
        inflateGetHeader(&zs_, &hdr_);
    }
    bool inflate_some(const char* p, size_t n, size_t& used) {
        zs_.next_in = (Bytef*)p;
        zs_.avail_in = (uInt)n;
        char buf[kChunk];
        for (;;) {
            zs_.next_out = (Bytef*)buf;
            zs_.avail_out = sizeof buf;
            int r = inflate(&zs_, Z_NO_FLUSH);
            size_t got = sizeof buf - zs_.avail_out;
            if (got && !out_(buf, got)) { err = "write error"; return false; }
            if (r == Z_STREAM_END) {
                if (first_) {
                    first_ = false;
                    name_buf_[sizeof name_buf_ - 1] = 0;
                    orig_name = name_buf_;
                    orig_mtime = (int64_t)hdr_.time;
                }
                in_stream_ = false;
                used = n - zs_.avail_in;
                return true;
            }
            if (r == Z_BUF_ERROR) { used = n; return true; }   // needs more input
            if (r != Z_OK) {
                std::string m = zs_.msg ? zs_.msg : "";
                if (first_ && zs_.total_out == 0 && (m == "incorrect header check" || m == "unknown compression method" ||
                                                    m == "unknown header flags set" || r == Z_STREAM_ERROR))
                    err = "not in gzip format";
                else if (m == "incorrect data check") err = "invalid compressed data--crc error";
                else if (m == "incorrect length check") err = "invalid compressed data--length error";
                else err = "invalid compressed data--format violated";
                return false;
            }
            if (zs_.avail_in == 0 && zs_.avail_out != 0) { used = n; return true; }
        }
    }
    z_stream zs_;
    gz_header hdr_;
    char name_buf_[1024];
    Sink out_;
    Between between_;
    bool ok_ = false, in_stream_ = true, first_ = true;
};

// ── compress (.Z), decode only: LZW as ncompress writes it. ──

class LzwDecoder : public Filter {
public:
    explicit LzwDecoder(Sink s) : out_(std::move(s)) {}
    bool feed(const char* p, size_t n) override {
        if (data_.size() + n > (512u << 20)) { err = "file too large"; return false; }
        data_.append(p, n);
        return true;
    }
    bool finish() override {
        const unsigned char* in = (const unsigned char*)data_.data();
        if (data_.size() < 3 || in[0] != 0x1f || in[1] != 0x9d) { err = "not in compressed format"; return false; }
        int maxbits = in[2] & 0x1f;
        bool block_mode = (in[2] & 0x80) != 0;
        if (maxbits < 9 || maxbits > 16) { err = "compressed with " + std::to_string(maxbits) + " bits, can only handle 16 bits"; return false; }
        const unsigned char* d = in + 3;
        uint64_t total = (uint64_t)(data_.size() - 3) * 8;
        long maxmaxcode = 1L << maxbits;
        int n_bits = 9;
        long maxcode = (1L << n_bits) - 1;
        long free_ent = block_mode ? 257 : 256;
        std::vector<uint16_t> prefix((size_t)maxmaxcode, 0);
        std::vector<uint8_t> suffix((size_t)maxmaxcode, 0);
        for (int c = 0; c < 256; c++) suffix[(size_t)c] = (uint8_t)c;
        uint64_t pos = 0, run = 0;
        long oldcode = -1;
        int finchar = 0;
        std::string out, stack;
        auto align = [&]() {
            uint64_t g = (uint64_t)n_bits << 3, p = pos - run;
            if (p) p = (p + g - 1) / g * g;
            pos = run + p;
        };
        for (;;) {
            if (free_ent > maxcode) {
                align();
                run = pos;
                n_bits++;
                maxcode = n_bits == maxbits ? maxmaxcode : (1L << n_bits) - 1;
                continue;
            }
            if (pos + (uint64_t)n_bits > total) break;
            size_t byte = (size_t)(pos >> 3);
            uint32_t w = d[byte];
            if (byte + 1 < data_.size() - 3) w |= (uint32_t)d[byte + 1] << 8;
            if (byte + 2 < data_.size() - 3) w |= (uint32_t)d[byte + 2] << 16;
            long code = (long)((w >> (pos & 7)) & ((1u << n_bits) - 1));
            pos += (uint64_t)n_bits;
            if (oldcode == -1) {
                if (code >= 256) { err = "corrupt input"; return false; }
                finchar = (int)code;
                oldcode = code;
                out.push_back((char)code);
                continue;
            }
            if (code == 256 && block_mode) {
                align();
                run = pos;
                free_ent = 256;
                n_bits = 9;
                maxcode = (1L << n_bits) - 1;
                continue;
            }
            long incode = code;
            stack.clear();
            if (code >= free_ent) {
                if (code > free_ent) { err = "corrupt input"; return false; }
                stack.push_back((char)finchar);
                code = oldcode;
            }
            while (code >= 256) {
                stack.push_back((char)suffix[(size_t)code]);
                code = prefix[(size_t)code];
            }
            finchar = suffix[(size_t)code];
            stack.push_back((char)finchar);
            out.append(stack.rbegin(), stack.rend());
            if (free_ent < maxmaxcode) {
                prefix[(size_t)free_ent] = (uint16_t)oldcode;
                suffix[(size_t)free_ent] = (uint8_t)finchar;
                free_ent++;
            }
            oldcode = incode;
            if (out.size() >= kChunk) {
                if (!out_(out.data(), out.size())) { err = "write error"; return false; }
                out.clear();
            }
        }
        if (!out.empty() && !out_(out.data(), out.size())) { err = "write error"; return false; }
        return true;
    }
private:
    Sink out_;
    std::string data_;
};

// ── bzip2 ──
#ifdef OC_HAVE_BZ2
class Bz2Encoder : public Filter {
public:
    Bz2Encoder(int level, Sink s) : out_(std::move(s)) {
        memset(&bz_, 0, sizeof bz_);
        ok_ = BZ2_bzCompressInit(&bz_, level >= 1 && level <= 9 ? level : 9, 0, 30) == BZ_OK;
        if (!ok_) err = "out of memory";
    }
    ~Bz2Encoder() override { if (ok_) BZ2_bzCompressEnd(&bz_); }
    bool feed(const char* p, size_t n) override { return ok_ && run(p, n, BZ_RUN); }
    bool finish() override { return ok_ && run(nullptr, 0, BZ_FINISH); }
private:
    bool run(const char* p, size_t n, int action) {
        bz_.next_in = (char*)p;
        bz_.avail_in = (unsigned)n;
        char buf[kChunk];
        for (;;) {
            bz_.next_out = buf;
            bz_.avail_out = sizeof buf;
            int r = BZ2_bzCompress(&bz_, action);
            size_t got = sizeof buf - bz_.avail_out;
            if (got && !out_(buf, got)) { err = "write error"; return false; }
            if (action == BZ_FINISH && r == BZ_STREAM_END) return true;
            if (r < 0) { err = "compression failed"; return false; }
            if (action == BZ_RUN && bz_.avail_in == 0) return true;
        }
    }
    bz_stream bz_;
    Sink out_;
    bool ok_ = false;
};

class Bz2Decoder : public Filter {
public:
    explicit Bz2Decoder(Sink s) : out_(std::move(s)) {
        between_.magic = "BZh";
        start();
    }
    ~Bz2Decoder() override { if (live_) BZ2_bzDecompressEnd(&bz_); }
    bool feed(const char* p, size_t n) override {
        while (n) {
            if (live_) {
                size_t used = 0;
                if (!run(p, n, used)) return false;
                p += used;
                n -= used;
                continue;
            }
            size_t used = between_.take(p, n);
            p += used;
            n -= used;
            if (between_.state == Between::Next) {
                std::string lead = between_.lead;
                between_ = Between{};
                between_.magic = "BZh";
                if (!start()) return false;
                size_t u = 0;
                if (!run(lead.data(), lead.size(), u)) return false;
            }
        }
        return true;
    }
    bool finish() override {
        if (live_) { err = "unexpected end of file"; return false; }
        if (between_.garbage_at_end()) garbage = true;
        return true;
    }
private:
    bool start() {
        memset(&bz_, 0, sizeof bz_);
        live_ = BZ2_bzDecompressInit(&bz_, 0, 0) == BZ_OK;
        if (!live_) err = "out of memory";
        return live_;
    }
    bool run(const char* p, size_t n, size_t& used) {
        bz_.next_in = (char*)p;
        bz_.avail_in = (unsigned)n;
        char buf[kChunk];
        for (;;) {
            bz_.next_out = buf;
            bz_.avail_out = sizeof buf;
            int r = BZ2_bzDecompress(&bz_);
            size_t got = sizeof buf - bz_.avail_out;
            if (got && !out_(buf, got)) { err = "write error"; return false; }
            if (r == BZ_STREAM_END) {
                used = n - bz_.avail_in;
                BZ2_bzDecompressEnd(&bz_);
                live_ = false;
                first_ = false;
                return true;
            }
            if (r != BZ_OK) {
                err = r == BZ_DATA_ERROR_MAGIC && first_ ? "not a bzip2 file" : r == BZ_MEM_ERROR ? "out of memory" : "data integrity error";
                return false;
            }
            if (bz_.avail_in == 0 && bz_.avail_out != 0) { used = n; return true; }
        }
    }
    bz_stream bz_;
    Sink out_;
    Between between_;
    bool live_ = false, first_ = true;
};
#endif

// ── xz / lzma ──
#ifdef OC_HAVE_LZMA
std::string lzma_message(lzma_ret r) {
    switch (r) {
        case LZMA_MEM_ERROR: return "Cannot allocate memory";
        case LZMA_MEMLIMIT_ERROR: return "Memory usage limit reached";
        case LZMA_FORMAT_ERROR: return "File format not recognized";
        case LZMA_OPTIONS_ERROR: return "Unsupported options";
        case LZMA_DATA_ERROR: return "Compressed data is corrupt";
        case LZMA_BUF_ERROR: return "Unexpected end of input";
        default: return "Internal error (bug)";
    }
}

class LzmaFilter : public Filter {
public:
    LzmaFilter(Kind k, bool encode, int level, bool extreme, Sink s) : out_(std::move(s)), encode_(encode) {
        lzma_ret r;
        uint32_t preset = (uint32_t)(level >= 0 && level <= 9 ? level : 6) | (extreme ? LZMA_PRESET_EXTREME : 0);
        if (encode && k == Kind::Xz) r = lzma_easy_encoder(&s_, preset, LZMA_CHECK_CRC64);
        else if (encode) {
            lzma_options_lzma opt;
            if (lzma_lzma_preset(&opt, preset)) r = LZMA_OPTIONS_ERROR;
            else r = lzma_alone_encoder(&s_, &opt);
        } else if (k == Kind::Lzma) r = lzma_alone_decoder(&s_, UINT64_MAX);
        else r = lzma_auto_decoder(&s_, UINT64_MAX, LZMA_CONCATENATED);
        ok_ = r == LZMA_OK;
        if (!ok_) err = lzma_message(r);
    }
    ~LzmaFilter() override { lzma_end(&s_); }
    bool feed(const char* p, size_t n) override { return ok_ && run(p, n, LZMA_RUN); }
    bool finish() override { return ok_ && run(nullptr, 0, LZMA_FINISH); }
private:
    bool run(const char* p, size_t n, lzma_action action) {
        s_.next_in = (const uint8_t*)p;
        s_.avail_in = n;
        uint8_t buf[kChunk];
        for (;;) {
            if (ended_) {
                if (s_.avail_in) garbage = true;
                return true;
            }
            s_.next_out = buf;
            s_.avail_out = sizeof buf;
            lzma_ret r = lzma_code(&s_, action);
            size_t got = sizeof buf - s_.avail_out;
            if (got && !out_((const char*)buf, got)) { err = "write error"; return false; }
            if (r == LZMA_STREAM_END) { ended_ = true; continue; }
            if (r != LZMA_OK) { err = lzma_message(r); return false; }
            if (action == LZMA_RUN && s_.avail_in == 0 && s_.avail_out != 0) return true;
        }
    }
    lzma_stream s_ = LZMA_STREAM_INIT;
    Sink out_;
    bool encode_, ok_ = false, ended_ = false;
};
#endif

// ── zstd ──
#ifdef OC_HAVE_ZSTD
class ZstdEncoder : public Filter {
public:
    ZstdEncoder(int level, Sink s) : out_(std::move(s)) {
        cctx_ = ZSTD_createCCtx();
        if (!cctx_) { err = "out of memory"; return; }
        ZSTD_CCtx_setParameter(cctx_, ZSTD_c_compressionLevel, level == kDefault ? 3 : level);
        ZSTD_CCtx_setParameter(cctx_, ZSTD_c_checksumFlag, 1);
    }
    ~ZstdEncoder() override { if (cctx_) ZSTD_freeCCtx(cctx_); }
    bool feed(const char* p, size_t n) override { return cctx_ && run(p, n, ZSTD_e_continue); }
    bool finish() override { return cctx_ && run(nullptr, 0, ZSTD_e_end); }
private:
    bool run(const char* p, size_t n, ZSTD_EndDirective mode) {
        ZSTD_inBuffer in{p, n, 0};
        std::vector<char> buf(ZSTD_CStreamOutSize());
        for (;;) {
            ZSTD_outBuffer out{buf.data(), buf.size(), 0};
            size_t r = ZSTD_compressStream2(cctx_, &out, &in, mode);
            if (ZSTD_isError(r)) { err = ZSTD_getErrorName(r); return false; }
            if (out.pos && !out_(buf.data(), out.pos)) { err = "write error"; return false; }
            if (mode == ZSTD_e_end ? r == 0 : in.pos == in.size) return true;
        }
    }
    ZSTD_CCtx* cctx_ = nullptr;
    Sink out_;
};

class ZstdDecoder : public Filter {
public:
    explicit ZstdDecoder(Sink s) : out_(std::move(s)) {
        dctx_ = ZSTD_createDCtx();
        if (!dctx_) err = "out of memory";
    }
    ~ZstdDecoder() override { if (dctx_) ZSTD_freeDCtx(dctx_); }
    bool feed(const char* p, size_t n) override {
        if (!dctx_) return false;
        ZSTD_inBuffer in{p, n, 0};
        std::vector<char> buf(ZSTD_DStreamOutSize());
        while (in.pos < in.size) {
            ZSTD_outBuffer out{buf.data(), buf.size(), 0};
            size_t r = ZSTD_decompressStream(dctx_, &out, &in);
            if (ZSTD_isError(r)) {
                ZSTD_ErrorCode c = ZSTD_getErrorCode(r);
                err = c == ZSTD_error_prefix_unknown && first_ ? "unsupported format"
                      : c == ZSTD_error_checksum_wrong        ? "checksum error"
                                                               : std::string("corrupted data: ") + ZSTD_getErrorName(r);
                return false;
            }
            if (out.pos && !out_(buf.data(), out.pos)) { err = "write error"; return false; }
            last_ = r;
            if (r == 0) first_ = false;
        }
        // Drain what is still buffered.
        for (;;) {
            ZSTD_outBuffer out{buf.data(), buf.size(), 0};
            ZSTD_inBuffer none{nullptr, 0, 0};
            size_t r = ZSTD_decompressStream(dctx_, &out, &none);
            if (ZSTD_isError(r) || out.pos == 0) break;
            if (!out_(buf.data(), out.pos)) { err = "write error"; return false; }
            last_ = r;
        }
        return true;
    }
    bool finish() override {
        if (!dctx_) return false;
        if (last_ != 0) { err = "premature end"; return false; }
        return true;
    }
private:
    ZSTD_DCtx* dctx_ = nullptr;
    Sink out_;
    size_t last_ = 1;
    bool first_ = true;
};
#endif

class Unavailable : public Filter {
public:
    explicit Unavailable(Kind k) { err = std::string(name(k)) + " is not built into this build"; }
    bool feed(const char*, size_t) override { return false; }
    bool finish() override { return false; }
};

}  // namespace

const char* name(Kind k) {
    switch (k) {
        case Kind::Gzip: return "gzip";
        case Kind::Bzip2: return "bzip2";
        case Kind::Xz: return "xz";
        case Kind::Lzma: return "lzma";
        case Kind::Zstd: return "zstd";
        case Kind::Compress: return "compress";
        default: return "none";
    }
}

bool available(Kind k) {
    switch (k) {
        case Kind::None: case Kind::Gzip: case Kind::Compress: return true;
#ifdef OC_HAVE_BZ2
        case Kind::Bzip2: return true;
#endif
#ifdef OC_HAVE_LZMA
        case Kind::Xz: case Kind::Lzma: return true;
#endif
#ifdef OC_HAVE_ZSTD
        case Kind::Zstd: return true;
#endif
        default: return false;
    }
}

Kind sniff(const void* data, size_t n) {
    const unsigned char* p = (const unsigned char*)data;
    if (n >= 2 && p[0] == 0x1f && p[1] == 0x8b) return Kind::Gzip;
    if (n >= 2 && p[0] == 0x1f && p[1] == 0x9d) return Kind::Compress;
    if (n >= 3 && p[0] == 'B' && p[1] == 'Z' && p[2] == 'h') return Kind::Bzip2;
    if (n >= 6 && memcmp(p, "\xfd" "7zXZ\0", 6) == 0) return Kind::Xz;
    if (n >= 4 && p[0] == 0x28 && p[1] == 0xb5 && p[2] == 0x2f && p[3] == 0xfd) return Kind::Zstd;
    if (n >= 13 && p[0] == 0x5d && p[1] == 0 && p[2] == 0) return Kind::Lzma;
    return Kind::None;
}

std::unique_ptr<Filter> encoder(Kind k, int level, Sink out, const std::string& gzip_name, int64_t gzip_mtime, bool extreme) {
    switch (k) {
        case Kind::None: return std::make_unique<Identity>(std::move(out));
        case Kind::Gzip: return std::make_unique<GzipEncoder>(level, std::move(out), gzip_name, gzip_mtime);
#ifdef OC_HAVE_BZ2
        case Kind::Bzip2: return std::make_unique<Bz2Encoder>(level, std::move(out));
#endif
#ifdef OC_HAVE_LZMA
        case Kind::Xz: case Kind::Lzma: return std::make_unique<LzmaFilter>(k, true, level, extreme, std::move(out));
#endif
#ifdef OC_HAVE_ZSTD
        case Kind::Zstd: return std::make_unique<ZstdEncoder>(level, std::move(out));
#endif
        default: {
            auto u = std::make_unique<Unavailable>(k);
            if (k == Kind::Compress) u->err = "compress (.Z) can only be read; use gzip";
            return u;
        }
    }
}

std::unique_ptr<Filter> decoder(Kind k, Sink out) {
    switch (k) {
        case Kind::None: return std::make_unique<Identity>(std::move(out));
        case Kind::Gzip: return std::make_unique<GzipDecoder>(std::move(out));
        case Kind::Compress: return std::make_unique<LzwDecoder>(std::move(out));
#ifdef OC_HAVE_BZ2
        case Kind::Bzip2: return std::make_unique<Bz2Decoder>(std::move(out));
#endif
#ifdef OC_HAVE_LZMA
        case Kind::Xz: case Kind::Lzma: return std::make_unique<LzmaFilter>(k, false, 0, false, std::move(out));
#endif
#ifdef OC_HAVE_ZSTD
        case Kind::Zstd: return std::make_unique<ZstdDecoder>(std::move(out));
#endif
        default: return std::make_unique<Unavailable>(k);
    }
}

bool xz_info(const std::string& data, XzInfo& out, std::string& err) {
#ifdef OC_HAVE_LZMA
    lzma_stream s = LZMA_STREAM_INIT;
    lzma_index* idx = nullptr;
    lzma_ret r = lzma_file_info_decoder(&s, &idx, UINT64_MAX, data.size());
    if (r != LZMA_OK) { err = lzma_message(r); return false; }
    s.next_in = (const uint8_t*)data.data();
    s.avail_in = data.size();
    for (;;) {
        r = lzma_code(&s, LZMA_RUN);
        if (r == LZMA_SEEK_NEEDED) {
            if (s.seek_pos > data.size()) { r = LZMA_DATA_ERROR; break; }
            s.next_in = (const uint8_t*)data.data() + s.seek_pos;
            s.avail_in = data.size() - (size_t)s.seek_pos;
            continue;
        }
        if (r != LZMA_OK) break;
        if (s.avail_in == 0) { r = LZMA_BUF_ERROR; break; }
    }
    lzma_end(&s);
    if (r != LZMA_STREAM_END) {
        if (idx) lzma_index_end(idx, nullptr);
        err = lzma_message(r);
        return false;
    }
    out.streams = lzma_index_stream_count(idx);
    out.blocks = lzma_index_block_count(idx);
    out.file_size = lzma_index_file_size(idx);
    out.uncompressed = lzma_index_uncompressed_size(idx);
    out.checks = lzma_index_checks(idx);
    out.padding = data.size() > out.file_size ? data.size() - out.file_size : 0;
    lzma_index_end(idx, nullptr);
    return true;
#else
    (void)data; (void)out;
    err = "xz is not built into this build";
    return false;
#endif
}

}  // namespace oc::codec
