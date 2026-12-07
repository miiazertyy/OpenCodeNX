// codec.hpp — streaming compression for the shell's gzip, bzip2, xz, zstd,
// tar and zip: bytes go in with feed(), what comes out goes to a sink as it is
// produced, so a large archive never has to fit in memory.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace oc::codec {

enum class Kind { None, Gzip, Bzip2, Xz, Lzma, Zstd, Compress };

// Returns false to stop (a write failed or the command was cancelled).
using Sink = std::function<bool(const char* p, size_t n)>;

class Filter {
public:
    virtual ~Filter() = default;
    virtual bool feed(const char* p, size_t n) = 0;   // false: see err
    virtual bool finish() = 0;                         // end of input
    std::string err;
    // Set by decoders.
    bool garbage = false;        // data after the last stream (ignored)
    std::string orig_name;       // gzip: the name stored in the header
    int64_t orig_mtime = 0;      // gzip: the time stored in the header (0 = none)
};

// level: 1-9 (xz 0-9, zstd -5..22); kDefault = the format's own default.
// gzip_name/gzip_mtime go into a gzip header (empty name / 0: none).
constexpr int kDefault = -1000;
std::unique_ptr<Filter> encoder(Kind k, int level, Sink out, const std::string& gzip_name = "", int64_t gzip_mtime = 0,
                                bool extreme = false);
std::unique_ptr<Filter> decoder(Kind k, Sink out);

// The format of data from its first bytes (Kind::None: not compressed).
Kind sniff(const void* p, size_t n);
// Built into this build (bzip2, xz and zstd come from libraries).
bool available(Kind k);
const char* name(Kind k);   // "gzip", "bzip2", "xz", "lzma", "zstd"

// xz --list: what the index of a .xz file says.
struct XzInfo {
    uint64_t streams = 0, blocks = 0, file_size = 0, uncompressed = 0, padding = 0;
    uint32_t checks = 0;   // bit mask of lzma_check values
};
bool xz_info(const std::string& data, XzInfo& out, std::string& err);

}  // namespace oc::codec
