// mtp.cpp — see mtp.hpp. Containers are little-endian: length (u32), type
// (u16: 1 command, 2 data, 3 response, 4 event), code (u16), transaction id
// (u32), then up to five u32 parameters or a dataset.
#include "mtp.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>

#include "util.hpp"
#include "vfs.hpp"

#ifndef APP_VERSION
#define APP_VERSION "0.0.0-dev"
#endif

namespace oc::mtp {

namespace {
enum : uint16_t {
    kCommand = 1,
    kData = 2,
    kResponse = 3,
};

enum : uint16_t {
    OpGetDeviceInfo = 0x1001,
    OpOpenSession = 0x1002,
    OpCloseSession = 0x1003,
    OpGetStorageIDs = 0x1004,
    OpGetStorageInfo = 0x1005,
    OpGetNumObjects = 0x1006,
    OpGetObjectHandles = 0x1007,
    OpGetObjectInfo = 0x1008,
    OpGetObject = 0x1009,
    OpDeleteObject = 0x100B,
    OpSendObjectInfo = 0x100C,
    OpSendObject = 0x100D,
    OpGetDevicePropDesc = 0x1014,
    OpGetDevicePropValue = 0x1015,
    OpSetDevicePropValue = 0x1016,
    OpMoveObject = 0x1019,
    OpCopyObject = 0x101A,
    OpGetPartialObject = 0x101B,
    OpGetObjectPropsSupported = 0x9801,
    OpGetObjectPropDesc = 0x9802,
    OpGetObjectPropValue = 0x9803,
    OpSetObjectPropValue = 0x9804,
    OpGetObjectPropList = 0x9805,
    OpGetPartialObject64 = 0x95C1,
};

enum : uint16_t {
    RcOK = 0x2001,
    RcGeneralError = 0x2002,
    RcSessionNotOpen = 0x2003,
    RcOperationNotSupported = 0x2005,
    RcParameterNotSupported = 0x2006,
    RcIncompleteTransfer = 0x2007,
    RcInvalidStorageID = 0x2008,
    RcInvalidObjectHandle = 0x2009,
    RcDevicePropNotSupported = 0x200A,
    RcStoreFull = 0x200C,
    RcAccessDenied = 0x200F,
    RcSpecificationByFormatUnsupported = 0x2014,
    RcNoValidObjectInfo = 0x2015,
    RcInvalidParentObject = 0x201A,
    RcInvalidParameter = 0x201D,
    RcInvalidObjectPropCode = 0xA801,
    RcInvalidObjectPropValue = 0xA803,
    RcSpecificationByGroupUnsupported = 0xA807,
    RcSpecificationByDepthUnsupported = 0xA808,
};

constexpr uint32_t kStorage = 0x00010001;
constexpr uint16_t kFormatUndefined = 0x3000, kFormatFolder = 0x3001;
constexpr uint16_t kPropStorageID = 0xDC01, kPropFormat = 0xDC02, kPropProtection = 0xDC03, kPropSize = 0xDC04,
                   kPropFileName = 0xDC07, kPropDateCreated = 0xDC08, kPropDateModified = 0xDC09, kPropParent = 0xDC0B,
                   kPropPUID = 0xDC41, kPropName = 0xDC44;
constexpr uint16_t kDevPropFriendlyName = 0xD402;
constexpr uint16_t kTypeU16 = 0x0004, kTypeU32 = 0x0006, kTypeU64 = 0x0008, kTypeU128 = 0x000A, kTypeStr = 0xFFFF;

const uint16_t kOps[] = {OpGetDeviceInfo,     OpOpenSession,       OpCloseSession,        OpGetStorageIDs,
                         OpGetStorageInfo,    OpGetNumObjects,     OpGetObjectHandles,    OpGetObjectInfo,
                         OpGetObject,         OpDeleteObject,      OpSendObjectInfo,      OpSendObject,
                         OpGetDevicePropDesc, OpGetDevicePropValue, OpMoveObject,         OpCopyObject,
                         OpGetPartialObject,  OpGetObjectPropsSupported, OpGetObjectPropDesc, OpGetObjectPropValue,
                         OpSetObjectPropValue, OpGetObjectPropList, OpGetPartialObject64};
const uint16_t kProps[] = {kPropStorageID, kPropFormat,     kPropProtection, kPropSize, kPropFileName,
                           kPropDateCreated, kPropDateModified, kPropParent,  kPropPUID, kPropName};

void put16(std::string& s, uint16_t v) {
    s += (char)(v & 0xff);
    s += (char)(v >> 8);
}
void put32(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; i++) s += (char)((v >> (8 * i)) & 0xff);
}
void put64(std::string& s, uint64_t v) {
    for (int i = 0; i < 8; i++) s += (char)((v >> (8 * i)) & 0xff);
}
uint16_t get16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

// An MTP string: a count of UTF-16 units with the final 0, then the units.
void put_str(std::string& s, const std::string& utf8) {
    std::vector<uint16_t> u;
    size_t i = 0;
    while (i < utf8.size() && u.size() < 253) {
        unsigned char c = (unsigned char)utf8[i];
        uint32_t cp = c;
        int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (extra) cp = c & (0x3F >> extra);
        for (int k = 1; k <= extra && i + k < utf8.size(); k++) cp = (cp << 6) | ((unsigned char)utf8[i + k] & 0x3F);
        i += 1 + extra;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            u.push_back((uint16_t)(0xD800 + (cp >> 10)));
            u.push_back((uint16_t)(0xDC00 + (cp & 0x3FF)));
        } else {
            u.push_back((uint16_t)cp);
        }
    }
    if (u.empty()) {
        s += '\0';
        return;
    }
    s += (char)(u.size() + 1);
    for (uint16_t x : u) put16(s, x);
    put16(s, 0);
}

// Reads an MTP string at `at`, moving past it.
bool get_str(const std::string& d, size_t& at, std::string& out) {
    out.clear();
    if (at >= d.size()) return false;
    size_t n = (unsigned char)d[at++];
    if (at + n * 2 > d.size()) return false;
    std::vector<uint16_t> u;
    for (size_t k = 0; k < n; k++) u.push_back(get16((const uint8_t*)d.data() + at + k * 2));
    at += n * 2;
    for (size_t k = 0; k < u.size(); k++) {
        uint32_t cp = u[k];
        if (cp == 0) break;
        if (cp >= 0xD800 && cp < 0xDC00 && k + 1 < u.size()) cp = 0x10000 + ((cp - 0xD800) << 10) + (u[++k] - 0xDC00);
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        } else {
            out += (char)(0xF0 | (cp >> 18));
            out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }
    return true;
}

template <typename T>
void put_array16(std::string& s, const T& v) {
    put32(s, (uint32_t)std::size(v));
    for (auto x : v) put16(s, (uint16_t)x);
}

std::string date_str(int64_t t) {
    time_t tt = (time_t)t;
    struct tm tmv;
    gmtime_r(&tt, &tmv);
    char b[32];
    strftime(b, sizeof b, "%Y%m%dT%H%M%S", &tmv);
    return b;
}

uint64_t fnv64(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

bool good_name(const std::string& n) {
    return !n.empty() && n != "." && n != ".." && n.find('/') == std::string::npos && n.find('\\') == std::string::npos &&
           n.find('\0') == std::string::npos;
}

std::string join_path(const std::string& dir, const std::string& name) { return dir == "/" ? "/" + name : dir + "/" + name; }
}  // namespace

Responder::Responder(Transport& t, std::string root, std::string device_name)
    : t_(t), root_(std::move(root)), name_(std::move(device_name)) {
    if (root_.empty()) root_ = "/";
}

uint32_t Responder::handle_for(const std::string& path, uint32_t parent) {
    auto it = by_path_.find(path);
    if (it != by_path_.end()) {
        objs_[it->second].parent = parent;
        return it->second;
    }
    uint32_t h = next_handle_++;
    if (next_handle_ == 0xFFFFFFFF) next_handle_ = 1;
    objs_[h] = Obj{path, parent};
    by_path_[path] = h;
    return h;
}

bool Responder::lookup(uint32_t h, Obj& out) {
    auto it = objs_.find(h);
    if (it == objs_.end()) return false;
    if (!vfs::exists(it->second.path)) {
        forget(it->second.path);
        return false;
    }
    out = it->second;
    return true;
}

void Responder::forget(const std::string& path) {
    std::string prefix = path + "/";
    for (auto it = by_path_.begin(); it != by_path_.end();) {
        if (it->first == path || it->first.compare(0, prefix.size(), prefix) == 0) {
            objs_.erase(it->second);
            it = by_path_.erase(it);
        } else {
            ++it;
        }
    }
}

void Responder::moved(const std::string& from, const std::string& to) {
    std::string prefix = from + "/";
    std::vector<std::pair<std::string, uint32_t>> moved_ones;
    for (auto it = by_path_.begin(); it != by_path_.end();) {
        if (it->first == from || it->first.compare(0, prefix.size(), prefix) == 0) {
            moved_ones.push_back({to + it->first.substr(from.size()), it->second});
            it = by_path_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto& m : moved_ones) {
        by_path_[m.first] = m.second;
        objs_[m.second].path = m.first;
    }
}

// The folder a parent handle stands for (0 and 0xFFFFFFFF: the top).
std::string Responder::dir_of(uint32_t parent, bool* ok) {
    *ok = true;
    if (parent == 0 || parent == 0xFFFFFFFF) return root_;
    Obj o;
    if (!lookup(parent, o) || !vfs::is_dir(o.path)) {
        *ok = false;
        return "";
    }
    return o.path;
}

// ── containers ──

bool Responder::respond(uint16_t code, uint32_t tid, std::vector<uint32_t> params) {
    std::string s;
    put32(s, (uint32_t)(12 + 4 * params.size()));
    put16(s, kResponse);
    put16(s, code);
    put32(s, tid);
    for (uint32_t p : params) put32(s, p);
    memcpy(t_.buffer(), s.data(), s.size());
    return t_.write(s.size());
}

bool Responder::send_data(uint16_t code, uint32_t tid, const std::string& payload) {
    std::string s;
    put32(s, (uint32_t)(12 + payload.size()));
    put16(s, kData);
    put16(s, code);
    put32(s, tid);
    s += payload;
    size_t off = 0, cap = t_.buffer_size();
    while (off < s.size()) {
        size_t n = std::min(cap, s.size() - off);
        memcpy(t_.buffer(), s.data() + off, n);
        if (!t_.write(n)) return false;
        off += n;
    }
    // A data phase that ends on a whole packet is closed by a zero-length one.
    if (s.size() % t_.packet_size() == 0) return t_.write(0);
    return true;
}

bool Responder::send_file(uint16_t code, uint32_t tid, FILE* f, uint64_t len) {
    uint64_t total = 12 + len;
    uint8_t* b = t_.buffer();
    size_t cap = t_.buffer_size();
    std::string h;
    put32(h, total > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)total);
    put16(h, kData);
    put16(h, code);
    put32(h, tid);
    memcpy(b, h.data(), 12);
    size_t fill = 12;
    uint64_t left = len, written = 0;
    bool ok = true;
    for (;;) {
        while (fill < cap && left > 0) {
            size_t want = (size_t)std::min<uint64_t>(cap - fill, left);
            size_t got = fread(b + fill, 1, want, f);
            if (got == 0) {
                // The file got shorter: pad, as the length was promised.
                memset(b + fill, 0, want);
                got = want;
            }
            fill += got;
            left -= got;
        }
        if (fill == 0) break;
        if (!t_.write(fill)) {
            ok = false;
            break;
        }
        written += fill;
        bool last = left == 0;
        fill = 0;
        if (last) break;
    }
    if (!ok) return false;
    if (written % t_.packet_size() == 0 && !t_.write(0)) return false;
    return true;
}

// Reads the PC's data container; out gets the payload (up to max bytes kept).
bool Responder::recv_data(std::string& out, size_t max) {
    out.clear();
    uint64_t total = 0, got = 0;
    bool first = true;
    for (;;) {
        long n = t_.read();
        if (n < 0) return false;
        const uint8_t* b = t_.buffer();
        size_t from = 0;
        if (first) {
            if (n == 0) continue;   // a zero-length packet left from before
            if (n < 12 || get16(b + 4) != kData) return true;   // no data phase
            total = get32(b);
            if (total == 0xFFFFFFFF) total = ~0ull;
            from = 12;
            got = 12;
            first = false;
        }
        size_t take = (size_t)n - from;
        if (out.size() < max) out.append((const char*)b + from, std::min(take, max - out.size()));
        got += take;
        if (got >= total || (size_t)n % t_.packet_size() != 0 || n == 0) return true;
    }
}

// The rest of a data phase nobody wants (an operation answered with an error).
bool Responder::drain_data() {
    std::string ignored;
    return recv_data(ignored, 0);
}

bool Responder::recv_file(const std::string& path, uint64_t expected, bool* disk_ok) {
    *disk_ok = true;
    FILE* f = fopen(vfs::real(path).c_str(), "wb");
    if (!f) *disk_ok = false;
    uint64_t total = 0, got = 0;
    bool first = true, link = true;
    for (;;) {
        long n = t_.read();
        if (n < 0) {
            link = false;
            break;
        }
        const uint8_t* b = t_.buffer();
        size_t from = 0;
        if (first) {
            if (n == 0) continue;
            if (n < 12 || get16(b + 4) != kData) break;
            total = get32(b);
            if (total == 0xFFFFFFFF) total = expected == ~0ull ? ~0ull : expected + 12;
            from = 12;
            got = 12;
            first = false;
        }
        size_t take = (size_t)n - from;
        if (f && take && fwrite(b + from, 1, take, f) != take) {
            *disk_ok = false;
            fclose(f);
            f = nullptr;
        }
        got += take;
        if (got >= total || (size_t)n % t_.packet_size() != 0 || n == 0) break;
    }
    if (f && fclose(f) != 0) *disk_ok = false;
    return link;
}

// ── datasets ──

std::string Responder::device_info() {
    std::string s;
    put16(s, 100);         // PTP version 1.00
    put32(s, 6);           // Microsoft's MTP extension
    put16(s, 100);
    put_str(s, "microsoft.com: 1.0; android.com: 1.0;");
    put16(s, 0);           // functional mode
    put_array16(s, kOps);
    put32(s, 0);           // events
    const uint16_t dev_props[] = {kDevPropFriendlyName};
    put_array16(s, dev_props);
    put32(s, 0);           // capture formats
    const uint16_t formats[] = {kFormatUndefined, kFormatFolder};
    put_array16(s, formats);
    put_str(s, "OpenCodeNX");
    put_str(s, name_);
    put_str(s, APP_VERSION);
    put_str(s, "OCNX" + std::to_string(fnv64(name_) % 100000000000ull));
    return s;
}

std::string Responder::storage_info() {
    uint64_t total = 0, free_bytes = 0;
    vfs::disk_space(root_, total, free_bytes);
    std::string s;
    put16(s, 0x0004);   // removable RAM (an SD card)
    put16(s, 0x0002);   // a hierarchical file system
    put16(s, 0x0000);   // read and write
    put64(s, total);
    put64(s, free_bytes);
    put32(s, 0xFFFFFFFF);
    put_str(s, root_ == "/" ? "SD card" : "SD card " + root_);
    put_str(s, "");
    return s;
}

std::string Responder::object_info(uint32_t h, const Obj& o) {
    (void)h;
    vfs::Stat st = vfs::stat(o.path);
    std::string s;
    put32(s, kStorage);
    put16(s, st.is_dir ? kFormatFolder : kFormatUndefined);
    put16(s, 0);
    put32(s, st.is_dir ? 0 : st.size > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)st.size);
    put16(s, 0);   // thumbnail format, size, width, height
    put32(s, 0);
    put32(s, 0);
    put32(s, 0);
    put32(s, 0);   // image width, height, depth
    put32(s, 0);
    put32(s, 0);
    put32(s, o.parent);
    put16(s, st.is_dir ? 0x0001 : 0x0000);   // a generic folder
    put32(s, 0);
    put32(s, 0);
    put_str(s, vfs::basename(o.path));
    put_str(s, date_str(st.mtime));
    put_str(s, date_str(st.mtime));
    put_str(s, "");
    return s;
}

std::string Responder::prop_value(uint32_t h, const Obj& o, uint16_t prop, bool* ok) {
    (void)h;
    *ok = true;
    vfs::Stat st = vfs::stat(o.path);
    std::string s;
    switch (prop) {
        case kPropStorageID: put32(s, kStorage); break;
        case kPropFormat: put16(s, st.is_dir ? kFormatFolder : kFormatUndefined); break;
        case kPropProtection: put16(s, 0); break;
        case kPropSize: put64(s, st.is_dir ? 0 : st.size); break;
        case kPropFileName:
        case kPropName: put_str(s, vfs::basename(o.path)); break;
        case kPropDateCreated:
        case kPropDateModified: put_str(s, date_str(st.mtime)); break;
        case kPropParent: put32(s, o.parent); break;
        case kPropPUID:
            put64(s, fnv64(o.path));
            put64(s, fnv64(o.path + "\x01"));
            break;
        default: *ok = false;
    }
    return s;
}

static uint16_t prop_type(uint16_t prop) {
    switch (prop) {
        case kPropStorageID:
        case kPropParent: return kTypeU32;
        case kPropFormat:
        case kPropProtection: return kTypeU16;
        case kPropSize: return kTypeU64;
        case kPropPUID: return kTypeU128;
        default: return kTypeStr;
    }
}

// ── commands ──

bool Responder::step() {
    long n = t_.read();
    if (n < 0) return false;
    if (n < 12) return true;   // a zero-length packet, or noise
    const uint8_t* b = t_.buffer();
    uint32_t len = get32(b);
    uint16_t type = get16(b + 4), code = get16(b + 6);
    uint32_t tid = get32(b + 8);
    if (type != kCommand) return true;   // a stray data phase
    std::vector<uint32_t> p;
    for (size_t at = 12; at + 4 <= std::min<size_t>(len, (size_t)n) && p.size() < 5; at += 4) p.push_back(get32(b + at));
    while (p.size() < 5) p.push_back(0);
    handle(code, tid, p);
    return true;
}

void Responder::run(const std::atomic<bool>& stop) {
    while (!stop.load() && step()) {
    }
}

void Responder::handle(uint16_t code, uint32_t tid, const std::vector<uint32_t>& p) {
    // Operations whose data comes from the PC.
    bool data_out = code == OpSendObjectInfo || code == OpSendObject || code == OpSetObjectPropValue ||
                    code == OpSetDevicePropValue;
    auto fail = [&](uint16_t rc) {
        if (data_out) drain_data();
        respond(rc, tid);
    };
    if (code == OpGetDeviceInfo) {
        send_data(code, tid, device_info());
        respond(RcOK, tid);
        return;
    }
    if (code == OpOpenSession) {
        // A PC that reconnects opens one again: start afresh.
        session_ = true;
        objs_.clear();
        by_path_.clear();
        next_handle_ = 1;
        pending_ = 0;
        respond(RcOK, tid);
        return;
    }
    if (!session_) return fail(RcSessionNotOpen);
    switch (code) {
        case OpCloseSession:
            session_ = false;
            respond(RcOK, tid);
            return;
        case OpGetStorageIDs: {
            std::string s;
            put32(s, 1);
            put32(s, kStorage);
            send_data(code, tid, s);
            respond(RcOK, tid);
            return;
        }
        case OpGetStorageInfo:
            if (p[0] != kStorage) return fail(RcInvalidStorageID);
            send_data(code, tid, storage_info());
            respond(RcOK, tid);
            return;
        case OpGetNumObjects:
        case OpGetObjectHandles: {
            if (p[0] != kStorage && p[0] != 0xFFFFFFFF) return fail(RcInvalidStorageID);
            uint16_t format = (uint16_t)p[1];
            bool ok;
            std::string dir = dir_of(p[2], &ok);
            if (!ok) return fail(RcInvalidParentObject);
            uint32_t parent = p[2] == 0xFFFFFFFF ? 0 : p[2];
            std::vector<vfs::Entry> es;
            vfs::list_dir(dir, es);
            std::sort(es.begin(), es.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
            std::vector<uint32_t> hs;
            for (const auto& e : es) {
                if (dir == "/" && !e.name.empty() && e.name[0] == '@') continue;
                if (format && format != (e.is_dir ? kFormatFolder : kFormatUndefined)) continue;
                hs.push_back(handle_for(join_path(dir, e.name), parent));
            }
            if (code == OpGetNumObjects) {
                respond(RcOK, tid, {(uint32_t)hs.size()});
                return;
            }
            std::string s;
            put32(s, (uint32_t)hs.size());
            for (uint32_t h : hs) put32(s, h);
            send_data(code, tid, s);
            respond(RcOK, tid);
            return;
        }
        case OpGetObjectInfo: {
            Obj o;
            if (!lookup(p[0], o)) return fail(RcInvalidObjectHandle);
            send_data(code, tid, object_info(p[0], o));
            respond(RcOK, tid);
            return;
        }
        case OpGetObject:
        case OpGetPartialObject:
        case OpGetPartialObject64: {
            Obj o;
            if (!lookup(p[0], o)) return fail(RcInvalidObjectHandle);
            vfs::Stat st = vfs::stat(o.path);
            if (st.is_dir) return fail(RcInvalidObjectHandle);
            uint64_t off = 0, len = st.size;
            if (code == OpGetPartialObject) {
                off = p[1];
                len = p[2];
            } else if (code == OpGetPartialObject64) {
                off = (uint64_t)p[1] | ((uint64_t)p[2] << 32);
                len = p[3];
            }
            if (off > st.size) off = st.size;
            len = std::min<uint64_t>(len, st.size - off);
            FILE* f = fopen(vfs::real(o.path).c_str(), "rb");
            if (!f) return fail(RcAccessDenied);
            if (off && fseeko(f, (off_t)off, SEEK_SET) != 0) {
                fclose(f);
                return fail(RcInvalidParameter);
            }
            bool sent = send_file(code, tid, f, len);
            fclose(f);
            if (!sent) return;
            if (code == OpGetObject) respond(RcOK, tid);
            else respond(RcOK, tid, {(uint32_t)len});
            return;
        }
        case OpDeleteObject: {
            if (p[0] == 0xFFFFFFFF) return fail(RcAccessDenied);
            Obj o;
            if (!lookup(p[0], o)) return fail(RcInvalidObjectHandle);
            std::string e;
            bool ok = vfs::is_dir(o.path) ? vfs::remove_tree(o.path, &e) : vfs::remove_file(o.path, &e);
            if (!ok) return fail(RcAccessDenied);
            forget(o.path);
            respond(RcOK, tid);
            return;
        }
        case OpSendObjectInfo: {
            std::string info;
            if (!recv_data(info, 4096)) return;
            if (p[0] != kStorage && p[0] != 0 && p[0] != 0xFFFFFFFF) return (void)respond(RcInvalidStorageID, tid);
            bool ok;
            std::string dir = dir_of(p[1], &ok);
            if (!ok) return (void)respond(RcInvalidParentObject, tid);
            if (info.size() < 53) return (void)respond(RcInvalidParameter, tid);
            const uint8_t* d = (const uint8_t*)info.data();
            uint16_t format = get16(d + 4);
            uint32_t size = get32(d + 8);
            size_t at = 52;
            std::string name;
            if (!get_str(info, at, name) || !good_name(name)) return (void)respond(RcInvalidParameter, tid);
            std::string path = join_path(dir, name);
            uint32_t parent = p[1] == 0xFFFFFFFF ? 0 : p[1];
            if (format == kFormatFolder) {
                std::string e;
                if (!vfs::is_dir(path) && !vfs::mkdirs(path, &e)) return (void)respond(RcAccessDenied, tid);
                uint32_t h = handle_for(path, parent);
                pending_ = 0;
                respond(RcOK, tid, {kStorage, p[1], h});
                return;
            }
            uint64_t total = 0, free_bytes = 0;
            if (size != 0xFFFFFFFF && vfs::disk_space(dir, total, free_bytes) && total > 0 && size > free_bytes)
                return (void)respond(RcStoreFull, tid);
            if (vfs::is_dir(path)) return (void)respond(RcAccessDenied, tid);
            // The file exists from now on (a 0-byte file may never get its data).
            if (!vfs::write_file(path, "")) return (void)respond(RcAccessDenied, tid);
            uint32_t h = handle_for(path, parent);
            pending_ = h;
            pending_size_ = size == 0xFFFFFFFF ? ~0ull : size;
            respond(RcOK, tid, {kStorage, p[1], h});
            return;
        }
        case OpSendObject: {
            Obj o;
            if (!pending_ || !lookup(pending_, o)) {
                pending_ = 0;
                return fail(RcNoValidObjectInfo);
            }
            uint32_t h = pending_;
            pending_ = 0;
            bool disk_ok = true;
            if (!recv_file(o.path, pending_size_, &disk_ok)) {
                vfs::remove_file(o.path);
                forget(o.path);
                (void)h;
                return;
            }
            if (!disk_ok) {
                vfs::remove_file(o.path);
                forget(o.path);
                respond(RcStoreFull, tid);
                return;
            }
            respond(RcOK, tid);
            return;
        }
        case OpMoveObject:
        case OpCopyObject: {
            Obj o;
            if (!lookup(p[0], o)) return fail(RcInvalidObjectHandle);
            if (p[1] != kStorage && p[1] != 0) return fail(RcInvalidStorageID);
            bool ok;
            std::string dir = dir_of(p[2], &ok);
            if (!ok) return fail(RcInvalidParentObject);
            std::string to = join_path(dir, vfs::basename(o.path));
            if (to == o.path || (to.size() > o.path.size() && to.compare(0, o.path.size() + 1, o.path + "/") == 0))
                return fail(RcInvalidParentObject);
            if (vfs::exists(to)) return fail(RcAccessDenied);
            uint32_t parent = p[2] == 0xFFFFFFFF ? 0 : p[2];
            std::string e;
            if (code == OpMoveObject) {
                if (!vfs::rename(o.path, to, &e)) return fail(RcAccessDenied);
                moved(o.path, to);
                objs_[p[0]].parent = parent;
                respond(RcOK, tid);
            } else {
                bool done = vfs::is_dir(o.path) ? vfs::copy_tree(o.path, to, &e) : vfs::copy_file(o.path, to, &e);
                if (!done) return fail(RcStoreFull);
                respond(RcOK, tid, {handle_for(to, parent)});
            }
            return;
        }
        case OpGetDevicePropDesc: {
            if (p[0] != kDevPropFriendlyName) return fail(RcDevicePropNotSupported);
            std::string s;
            put16(s, kDevPropFriendlyName);
            put16(s, kTypeStr);
            s += '\0';   // read only
            put_str(s, name_);
            put_str(s, name_);
            s += '\0';
            send_data(code, tid, s);
            respond(RcOK, tid);
            return;
        }
        case OpGetDevicePropValue: {
            if (p[0] != kDevPropFriendlyName) return fail(RcDevicePropNotSupported);
            std::string s;
            put_str(s, name_);
            send_data(code, tid, s);
            respond(RcOK, tid);
            return;
        }
        case OpGetObjectPropsSupported: {
            std::string s;
            put_array16(s, kProps);
            send_data(code, tid, s);
            respond(RcOK, tid);
            return;
        }
        case OpGetObjectPropDesc: {
            uint16_t prop = (uint16_t)p[0];
            if (std::find(std::begin(kProps), std::end(kProps), prop) == std::end(kProps)) return fail(RcInvalidObjectPropCode);
            uint16_t type = prop_type(prop);
            std::string s;
            put16(s, prop);
            put16(s, type);
            s += (char)(prop == kPropFileName ? 1 : 0);   // the file name can be set (a rename)
            switch (type) {
                case kTypeU16: put16(s, 0); break;
                case kTypeU32: put32(s, 0); break;
                case kTypeU64: put64(s, 0); break;
                case kTypeU128:
                    put64(s, 0);
                    put64(s, 0);
                    break;
                default: s += '\0';
            }
            put32(s, 0);   // group
            s += '\0';     // no form
            send_data(code, tid, s);
            respond(RcOK, tid);
            return;
        }
        case OpGetObjectPropValue: {
            Obj o;
            if (!lookup(p[0], o)) return fail(RcInvalidObjectHandle);
            bool ok;
            std::string v = prop_value(p[0], o, (uint16_t)p[1], &ok);
            if (!ok) return fail(RcInvalidObjectPropCode);
            send_data(code, tid, v);
            respond(RcOK, tid);
            return;
        }
        case OpSetObjectPropValue: {
            std::string v;
            if (!recv_data(v, 1024)) return;
            Obj o;
            if (!lookup(p[0], o)) return (void)respond(RcInvalidObjectHandle, tid);
            if ((uint16_t)p[1] != kPropFileName) return (void)respond(RcAccessDenied, tid);
            size_t at = 0;
            std::string name;
            if (!get_str(v, at, name) || !good_name(name)) return (void)respond(RcInvalidObjectPropValue, tid);
            std::string to = join_path(vfs::dirname(o.path), name);
            if (to != o.path) {
                if (vfs::exists(to)) return (void)respond(RcAccessDenied, tid);
                std::string e;
                if (!vfs::rename(o.path, to, &e)) return (void)respond(RcAccessDenied, tid);
                moved(o.path, to);
            }
            respond(RcOK, tid);
            return;
        }
        case OpGetObjectPropList: {
            uint32_t h = p[0], prop = p[2], group = p[3], depth = p[4];
            if (prop == 0 && group != 0) return fail(RcSpecificationByGroupUnsupported);
            std::vector<std::pair<uint32_t, Obj>> which;
            if (depth == 0) {
                Obj o;
                if (h == 0 || h == 0xFFFFFFFF || !lookup(h, o)) return fail(RcInvalidObjectHandle);
                which.push_back({h, o});
            } else if (depth == 1) {
                bool ok;
                std::string dir = dir_of(h, &ok);
                if (!ok) return fail(RcInvalidObjectHandle);
                uint32_t parent = h == 0xFFFFFFFF ? 0 : h;
                std::vector<vfs::Entry> es;
                vfs::list_dir(dir, es);
                std::sort(es.begin(), es.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
                for (const auto& e : es) {
                    if (dir == "/" && !e.name.empty() && e.name[0] == '@') continue;
                    std::string path = join_path(dir, e.name);
                    uint32_t ch = handle_for(path, parent);
                    which.push_back({ch, objs_[ch]});
                }
            } else {
                return fail(RcSpecificationByDepthUnsupported);
            }
            if (prop != 0xFFFFFFFF && std::find(std::begin(kProps), std::end(kProps), (uint16_t)prop) == std::end(kProps))
                return fail(RcInvalidObjectPropCode);
            std::string body;
            uint32_t count = 0;
            for (auto& w : which) {
                for (uint16_t pc : kProps) {
                    if (prop != 0xFFFFFFFF && pc != prop) continue;
                    bool ok;
                    std::string v = prop_value(w.first, w.second, pc, &ok);
                    if (!ok) continue;
                    put32(body, w.first);
                    put16(body, pc);
                    put16(body, prop_type(pc));
                    body += v;
                    count++;
                }
            }
            std::string s;
            put32(s, count);
            s += body;
            send_data(code, tid, s);
            respond(RcOK, tid);
            return;
        }
        default:
            fail(RcOperationNotSupported);
            return;
    }
}

#ifndef __SWITCH__
// Off the console there is no USB device port to be.
bool supported() { return false; }
bool start(std::string* err) {
    if (err) *err = "MTP needs the console's USB port";
    return false;
}
void stop() {}
bool running() { return false; }
std::string status() { return "only on the console"; }
#endif

}  // namespace oc::mtp
