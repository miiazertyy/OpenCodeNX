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
};

class Reader {
public:
    bool open(const std::string& vpath, std::string* err = nullptr);
    ~Reader();
    const std::vector<Entry>& entries() const { return entries_; }
    bool read(const Entry& e, std::string& out, std::string* err = nullptr);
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
};

// A safe relative path from an archive name: no "..", no absolute paths.
std::string sanitize_entry_path(const std::string& name);

// gzip a buffer, or unpack a gzip (or zlib) buffer up to max_out bytes.
bool gzip(std::string_view in, std::string& out);
bool gunzip(std::string_view in, std::string& out, size_t max_out = 64u << 20);

}  // namespace oc::zip
