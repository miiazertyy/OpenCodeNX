// zip.hpp — minimal ZIP reader (stored + deflate) on zlib, for installing
// homebrew packages and for the `unzip` shell command.
#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace oc::zip {

struct Entry {
    std::string name;          // path inside the archive ("switch/app/app.nro")
    uint64_t compressed = 0;
    uint64_t size = 0;
    uint16_t method = 0;       // 0 = stored, 8 = deflate
    uint32_t crc = 0;
    uint64_t local_offset = 0;
    bool is_dir = false;
    uint16_t flags = 0;        // bit 0: encrypted; bits 1-2: deflate level
    uint16_t dos_time = 0, dos_date = 0;
    int64_t mtime = 0;         // from the "UT" extra field (UTC), or 0
    uint32_t attrs = 0;        // external attributes (Unix mode << 16)
    uint16_t made_by = 0;
    uint16_t internal = 0;     // internal attributes (bit 0: text)
    uint16_t extra_len = 0;    // central extra field length
};

class Reader {
public:
    bool open(const std::string& vpath, std::string* err = nullptr);
    ~Reader();
    void close();   // done with the file (before replacing it)
    const std::vector<Entry>& entries() const { return entries_; }
    bool read(const Entry& e, std::string& out, std::string* err = nullptr);
    // Streams an entry's data (checking its CRC) through sink.
    bool stream(const Entry& e, const std::function<bool(const char*, size_t)>& sink, std::string* err = nullptr);
    // Copies an entry's local header and compressed data as they are.
    bool copy_raw(const Entry& e, const std::function<bool(const char*, size_t)>& sink, std::string* err = nullptr);
    uint64_t raw_size(const Entry& e);   // local header + data (+ descriptor)
    const std::string& comment() const { return comment_; }
    // Streams an entry to a virtual path (creates parent folders).
    bool extract_to(const Entry& e, const std::string& vpath, std::string* err = nullptr);
    // Extracts everything under dest_dir. `filter` may rename (return the new
    // relative path) or skip (return "") each entry. Returns the files written.
    bool extract_all(const std::string& dest_dir, std::vector<std::string>* written,
                     const std::function<std::string(const Entry&)>& filter = nullptr,
                     std::string* err = nullptr);
private:
    bool data_offset(const Entry& e, uint64_t& off, std::string* err);
    void* f_ = nullptr;
    std::vector<Entry> entries_;
    std::string comment_;
};

// A safe relative path from an archive name: no "..", no absolute paths.
std::string sanitize_entry_path(const std::string& name);

// gzip a buffer, or unpack a gzip (or zlib) buffer up to max_out bytes.
bool gzip(std::string_view in, std::string& out);
bool gunzip(std::string_view in, std::string& out, size_t max_out = 64u << 20);
// Unpack a Brotli stream (RFC 7932) up to max_out bytes.
bool unbrotli(std::string_view in, std::string& out, size_t max_out = 64u << 20);
// A file the app carries packed (the Makefile's romfs rule): vpath itself,
// or vpath.br (Brotli) or vpath.gz (gzip), unpacked.
bool read_bundled(const std::string& vpath, std::string& out, size_t max_out = 64u << 20);

}  // namespace oc::zip
