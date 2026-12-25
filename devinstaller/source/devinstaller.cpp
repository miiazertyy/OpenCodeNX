// devinstaller.cpp: finding, downloading, checking and unpacking the newest build
// of main (see devinstaller.hpp).
#include "devinstaller.hpp"

#include <curl/curl.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <strings.h>
#include <thread>
#include <vector>

#include "../../src/core/util.hpp"

namespace devinstaller {
namespace {

#ifndef OCNX_BUILD
#define OCNX_BUILD "host"
#endif

const char* kAgent = "OpenCodeNX-DevInstaller/" OCNX_BUILD;

bool is_hex(const std::string& s) {
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return !s.empty();
}

struct File {
    FILE* f = nullptr;
    explicit File(FILE* f) : f(f) {}
    ~File() { if (f) fclose(f); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    bool close() { bool ok = f && fclose(f) == 0; f = nullptr; return ok; }
};

struct Curl {
    CURL* c = curl_easy_init();
    curl_slist* headers = nullptr;
    ~Curl() {
        if (headers) curl_slist_free_all(headers);
        if (c) curl_easy_cleanup(c);
    }
};

// Options both requests share.
void setup(Curl& h, const Source& src, const std::string& url, bool github) {
    curl_easy_setopt(h.c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(h.c, CURLOPT_USERAGENT, kAgent);
    curl_easy_setopt(h.c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h.c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(h.c, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(h.c, CURLOPT_CONNECTTIMEOUT, 20L);
    // A stalled download ends after 60 s with less than a byte a second.
    curl_easy_setopt(h.c, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(h.c, CURLOPT_LOW_SPEED_TIME, 60L);
    if (const char* ca = getenv("SSL_CERT_FILE")) curl_easy_setopt(h.c, CURLOPT_CAINFO, ca);
    if (github) {
        h.headers = curl_slist_append(h.headers, "Accept: application/vnd.github+json");
        h.headers = curl_slist_append(h.headers, "X-GitHub-Api-Version: 2022-11-28");
        // curl drops this header when GitHub sends it on to its storage,
        // which is on another host.
        if (!src.token.empty())
            h.headers = curl_slist_append(h.headers, ("Authorization: Bearer " + src.token).c_str());
    }
    if (h.headers) curl_easy_setopt(h.c, CURLOPT_HTTPHEADER, h.headers);
}

size_t to_string(char* p, size_t sz, size_t n, void* ud) {
    std::string* s = (std::string*)ud;
    if (s->size() > (8u << 20)) return 0;   // no list is this long
    s->append(p, sz * n);
    return sz * n;
}

// What GitHub says went wrong, from its error answer's "message".
std::string github_says(long status, const std::string& body) {
    std::string out = "GitHub answered " + std::to_string(status);
    oc::Json j;
    if (oc::Json::parse(body, j, nullptr, false) && !j["message"].str().empty()) out += ": " + j["message"].str();
    if (status == 403 || status == 429) out += " (it limits how often it's asked without a token; try again within the hour)";
    return out;
}

// nightly.link down or overloaded: when GitHub is slow to it, it answers
// 504 after a minute, for every repository.
std::string proxy_says(long status, CURLcode rc) {
    std::string what = status >= 500 ? "nightly.link answered " + std::to_string(status)
                                     : std::string("nightly.link didn't answer (") + curl_easy_strerror(rc) + ")";
    return what + ": that free service, which passes builds on without a GitHub sign-in, is down or overloaded; "
                  "it isn't your console. Try again later, or put a GitHub token in /switch/OpenCodeNX/github-token.txt "
                  "and the build comes straight from GitHub";
}

bool is_proxy(const Source& src, const std::string& url) {
    return !src.proxy.empty() && url.compare(0, src.proxy.size(), src.proxy) == 0;
}

}  // namespace

bool proxy_down(const std::string& err) { return err.compare(0, 12, "nightly.link") == 0; }

namespace {

struct Download {
    File* out;
    oc::Sha256 sha;
    uint64_t got = 0, size = 0;
    const std::function<bool(uint64_t, uint64_t)>* progress;
    bool stopped = false, too_big = false;
    long status = 0;
    std::string error_body;   // the start of an error answer
};

size_t on_data(char* p, size_t sz, size_t n, void* ud) {
    Download* d = (Download*)ud;
    size_t len = sz * n;
    if (d->status >= 400) {
        if (d->error_body.size() < 4096) d->error_body.append(p, len);
        return len;
    }
    if (d->size && d->got + len > d->size) { d->too_big = true; return 0; }
    if (fwrite(p, 1, len, d->out->f) != len) return 0;
    d->sha.update(p, len);
    d->got += len;
    return len;
}

int on_progress(void* ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    Download* d = (Download*)ud;
    if (*d->progress && !(*d->progress)(d->got, d->size)) { d->stopped = true; return 1; }
    return 0;
}

// The last status line's code, as curl's write callback can't ask for it.
size_t on_header(char* p, size_t sz, size_t n, void* ud) {
    Download* d = (Download*)ud;
    size_t len = sz * n;
    if (len > 5 && memcmp(p, "HTTP/", 5) == 0) {
        const char* sp = (const char*)memchr(p, ' ', len);
        d->status = sp ? strtol(sp + 1, nullptr, 10) : 0;
        d->error_body.clear();
    }
    return len;
}

// ---- zip -------------------------------------------------------------------

uint16_t le16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
uint64_t le64(const uint8_t* p) { return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32; }

bool read_at(FILE* f, uint64_t at, void* buf, size_t n) {
    return fseeko(f, (off_t)at, SEEK_SET) == 0 && fread(buf, 1, n, f) == n;
}

struct Entry {
    std::string name;
    uint16_t method = 0, flags = 0;
    uint32_t crc = 0;
    uint64_t packed = 0, size = 0, header = 0;
};

using ReadAt = std::function<bool(uint64_t at, void* buf, size_t n)>;

// The zip's entries, from its central directory at the end (which has the
// sizes when the entry itself has them after its data).
bool entries(const ReadAt& read, uint64_t len, std::vector<Entry>& out, std::string& err) {
    if (len < 22) { err = "the download isn't a zip (" + std::to_string(len) + " bytes)"; return false; }
    // The end record is in the last 22 + 65535 bytes (after it: a comment).
    size_t tail = (size_t)std::min<uint64_t>(len, 22 + 65535);
    std::vector<uint8_t> t(tail);
    if (!read(len - tail, t.data(), tail)) { err = "the zip can't be read"; return false; }
    long eocd = -1;
    for (long i = (long)tail - 22; i >= 0; i--)
        if (le32(&t[i]) == 0x06054b50) { eocd = i; break; }
    if (eocd < 0) { err = "the download isn't a zip (no central directory)"; return false; }
    uint64_t count = le16(&t[eocd + 10]), cd_size = le32(&t[eocd + 12]), cd_at = le32(&t[eocd + 16]);
    if (count == 0xFFFF || cd_size == 0xFFFFFFFF || cd_at == 0xFFFFFFFF) {
        // zip64: its locator is just before the end record.
        uint64_t loc_at = len - tail + (uint64_t)eocd - 20;
        uint8_t loc[20], z[56];
        if ((uint64_t)eocd < 20 || !read(loc_at, loc, 20) || le32(loc) != 0x07064b50 ||
            !read(le64(loc + 8), z, 56) || le32(z) != 0x06064b50) {
            err = "the zip's zip64 end record is missing";
            return false;
        }
        count = le64(z + 32);
        cd_size = le64(z + 40);
        cd_at = le64(z + 48);
    }
    if (cd_at + cd_size > len || cd_size > (64u << 20)) { err = "the zip's central directory is out of place"; return false; }
    std::vector<uint8_t> cd((size_t)cd_size);
    if (cd_size && !read(cd_at, cd.data(), cd.size())) { err = "the zip can't be read"; return false; }
    size_t p = 0;
    for (uint64_t i = 0; i < count; i++) {
        if (p + 46 > cd.size() || le32(&cd[p]) != 0x02014b50) { err = "the zip's central directory is damaged"; return false; }
        Entry e;
        e.flags = le16(&cd[p + 8]);
        e.method = le16(&cd[p + 10]);
        e.crc = le32(&cd[p + 16]);
        e.packed = le32(&cd[p + 20]);
        e.size = le32(&cd[p + 24]);
        size_t name_len = le16(&cd[p + 28]), extra_len = le16(&cd[p + 30]), comment_len = le16(&cd[p + 32]);
        e.header = le32(&cd[p + 42]);
        if (p + 46 + name_len + extra_len + comment_len > cd.size()) { err = "the zip's central directory is damaged"; return false; }
        e.name.assign((const char*)&cd[p + 46], name_len);
        // zip64 sizes, in the order of the fields that are 0xFFFFFFFF.
        for (size_t x = p + 46 + name_len, end = x + extra_len; x + 4 <= end;) {
            uint16_t id = le16(&cd[x]), n = le16(&cd[x + 2]);
            if (x + 4 + n > end) break;
            if (id == 0x0001) {
                size_t q = x + 4, qe = q + n;
                if (e.size == 0xFFFFFFFF && q + 8 <= qe) { e.size = le64(&cd[q]); q += 8; }
                if (e.packed == 0xFFFFFFFF && q + 8 <= qe) { e.packed = le64(&cd[q]); q += 8; }
                if (e.header == 0xFFFFFFFF && q + 8 <= qe) { e.header = le64(&cd[q]); q += 8; }
            }
            x += 4 + n;
        }
        out.push_back(std::move(e));
        p += 46 + name_len + extra_len + comment_len;
    }
    return true;
}

std::string mb(uint64_t n) {
    char b[32];
    snprintf(b, sizeof b, "%.1f MB", n / 1048576.0);
    return b;
}

}  // namespace

bool newest_build(const oc::Json& list, Build& out, std::string& err) {
    const oc::Json& arts = list["artifacts"];
    if (!arts.is_array()) { err = "GitHub's list of builds is missing"; return false; }
    bool found = false;
    for (const oc::Json& a : arts.elements()) {
        std::string name = a["name"].str();
        const std::string prefix = "OpenCodeNX-dev-";
        if (name.size() != prefix.size() + 7 || name.compare(0, prefix.size(), prefix) != 0) continue;
        if (!is_hex(name.substr(prefix.size()))) continue;
        if (a["expired"].boolean(false)) continue;
        const oc::Json& run = a["workflow_run"];
        if (run["head_branch"].str() != "main") continue;
        std::string made = a["created_at"].str();
        // ISO 8601 times in UTC sort as text.
        if (found && made <= out.made) continue;
        Build b;
        b.artifact = (uint64_t)a["id"].integer();
        b.run = (uint64_t)run["id"].integer();
        b.size = (uint64_t)a["size_in_bytes"].integer();
        b.name = name;
        b.version = name.substr(std::string("OpenCodeNX-").size());
        b.commit = run["head_sha"].str();
        b.made = made;
        std::string digest = a["digest"].str();
        if (digest.compare(0, 7, "sha256:") == 0 && digest.size() == 7 + 64 && is_hex(digest.substr(7)))
            b.sha256 = digest.substr(7);
        if (!b.artifact) continue;
        out = b;
        found = true;
    }
    if (!found) err = "GitHub has no build of main right now (they're kept for 90 days)";
    return found;
}

bool newest_self(const oc::Json& list, Build& out) {
    bool found = false;
    for (const oc::Json& a : list["artifacts"].elements()) {
        const oc::Json& run = a["workflow_run"];
        std::string sha = run["head_sha"].str(), made = a["created_at"].str();
        if (a["name"].str() != "OpenCodeNX-DevInstaller" || a["expired"].boolean(false) || run["head_branch"].str() != "main") continue;
        if (sha.size() < 7 || !is_hex(sha.substr(0, 7)) || !a["id"].integer() || (found && made <= out.made)) continue;
        Build b;
        b.artifact = (uint64_t)a["id"].integer();
        b.run = (uint64_t)run["id"].integer();
        b.size = (uint64_t)a["size_in_bytes"].integer();
        b.name = "OpenCodeNX-DevInstaller";
        b.version = "dev-" + sha.substr(0, 7);
        b.commit = sha;
        b.made = made;
        std::string digest = a["digest"].str();
        if (digest.compare(0, 7, "sha256:") == 0 && digest.size() == 7 + 64 && is_hex(digest.substr(7))) b.sha256 = digest.substr(7);
        out = b;
        found = true;
    }
    return found;
}

std::string run_state(const oc::Json& run) {
    std::string status = run["status"].str(), done = run["conclusion"].str();
    if (status != "completed") return status.empty() ? "unknown" : "still running";
    if (done == "success") return "passed";
    if (done == "failure") return "failed";
    if (done == "cancelled") return "cancelled";
    return done.empty() ? "unknown" : done;
}

std::string zip_url(const Source& src, const Build& b) {
    if (!src.token.empty())
        return src.api + "/repos/" + kRepo + "/actions/artifacts/" + std::to_string(b.artifact) + "/zip";
    return src.proxy + "/" + kRepo + "/actions/artifacts/" + std::to_string(b.artifact) + ".zip";
}

bool get_json(const Source& src, const std::string& path, oc::Json& out, std::string& err) {
    Curl h;
    if (!h.c) { err = "curl didn't start"; return false; }
    std::string body;
    setup(h, src, src.api + path, true);
    curl_easy_setopt(h.c, CURLOPT_TIMEOUT, 60L);
    curl_easy_setopt(h.c, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(h.c, CURLOPT_WRITEFUNCTION, to_string);
    curl_easy_setopt(h.c, CURLOPT_WRITEDATA, &body);
    CURLcode rc = curl_easy_perform(h.c);
    if (rc != CURLE_OK) { err = std::string("GitHub didn't answer: ") + curl_easy_strerror(rc); return false; }
    long status = 0;
    curl_easy_getinfo(h.c, CURLINFO_RESPONSE_CODE, &status);
    if (status != 200) { err = github_says(status, body); return false; }
    std::string perr;
    if (!oc::Json::parse(body, out, &perr, false)) { err = "GitHub's answer isn't JSON: " + perr; return false; }
    return true;
}

bool check_token(const Source& from, const std::string& token, uint64_t artifact, std::string& err) {
    Source src = from;
    src.token = token;
    std::string url = src.api + "/repos/" + kRepo + "/actions/artifacts?per_page=1";
    if (artifact) {
        Build b;
        b.artifact = artifact;
        url = zip_url(src, b);
    }
    Curl h;
    if (!h.c) { err = "curl didn't start"; return false; }
    std::string body;
    setup(h, src, url, true);
    curl_easy_setopt(h.c, CURLOPT_FOLLOWLOCATION, 0L);   // where the zip is is enough: it isn't downloaded
    curl_easy_setopt(h.c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(h.c, CURLOPT_WRITEFUNCTION, to_string);
    curl_easy_setopt(h.c, CURLOPT_WRITEDATA, &body);
    CURLcode rc = curl_easy_perform(h.c);
    if (rc != CURLE_OK) { err = std::string("GitHub didn't answer: ") + curl_easy_strerror(rc); return false; }
    long status = 0;
    curl_easy_getinfo(h.c, CURLINFO_RESPONSE_CODE, &status);
    if (status == 200 || (artifact && status >= 300 && status < 400)) return true;
    oc::Json j;
    std::string says;
    if (oc::Json::parse(body, j, nullptr, false) && !j["message"].str().empty()) says = " (it says \"" + j["message"].str() + "\")";
    if (status == 401) err = "GitHub doesn't take this token" + says + ". Copy it again, or make a new one.";
    else if (status == 403 || status == 404)
        err = "GitHub takes the token but doesn't hand over the builds with it" + says +
              ". A classic token with no box ticked does: github.com/settings/tokens/new.";
    else err = github_says(status, body);
    return false;
}

bool download(const Source& src, const std::string& url, const std::string& path, uint64_t size,
              const std::string& sha256, const std::function<bool(uint64_t, uint64_t)>& progress, std::string& err) {
    std::string part = path + ".part";
    Download d;
    err.clear();
    {
        File out(fopen(part.c_str(), "wb"));
        if (!out.f) { err = "can't write " + part; return false; }
        Curl h;
        if (!h.c) { err = "curl didn't start"; return false; }
        std::string api = src.api + "/repos/";
        bool github = url.compare(0, api.size(), api) == 0;
        setup(h, src, url, github);
        d.out = &out;
        d.size = size;
        d.progress = &progress;
        curl_easy_setopt(h.c, CURLOPT_WRITEFUNCTION, on_data);
        curl_easy_setopt(h.c, CURLOPT_WRITEDATA, &d);
        curl_easy_setopt(h.c, CURLOPT_HEADERFUNCTION, on_header);
        curl_easy_setopt(h.c, CURLOPT_HEADERDATA, &d);
        curl_easy_setopt(h.c, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(h.c, CURLOPT_XFERINFOFUNCTION, on_progress);
        curl_easy_setopt(h.c, CURLOPT_XFERINFODATA, &d);
        CURLcode rc = curl_easy_perform(h.c);
        long status = 0;
        curl_easy_getinfo(h.c, CURLINFO_RESPONSE_CODE, &status);
        bool closed = out.close();
        if (d.stopped) err = "stopped";
        else if (d.too_big) err = "the download is bigger than GitHub said (" + mb(size) + ")";
        else if (status >= 500 && is_proxy(src, url)) err = proxy_says(status, rc);
        else if (status >= 400) {
            err = github ? github_says(status, d.error_body) : "the download answered " + std::to_string(status);
            if (!github && status == 404) err += " (the build may have expired; try again)";
        } else if (rc != CURLE_OK && status == 0 && is_proxy(src, url)) err = proxy_says(0, rc);
        else if (rc != CURLE_OK) err = std::string("the download broke: ") + curl_easy_strerror(rc);
        else if (!closed) err = "the SD card didn't take all of " + part;
        else if (size && d.got != size)
            err = "the download stopped at " + mb(d.got) + " of " + mb(size);
        else if (!sha256.empty() && d.sha.hex() != sha256)
            err = "the download doesn't match the build GitHub made (its SHA-256 differs)";
    }
    if (!err.empty()) { remove(part.c_str()); return false; }
    remove(path.c_str());
    if (rename(part.c_str(), path.c_str()) != 0) { err = "can't rename " + part; remove(part.c_str()); return false; }
    return true;
}

bool is_nro(const std::string& path) {
    File f(fopen(path.c_str(), "rb"));
    uint8_t h[0x20];
    return f.f && fread(h, 1, sizeof h, f.f) == sizeof h && memcmp(h + 0x10, "NRO0", 4) == 0;
}

bool unpack_nro(const std::string& zip_path, const std::string& out_path, std::string& err, const std::string& name) {
    err.clear();
    File zf(fopen(zip_path.c_str(), "rb"));
    if (!zf.f) { err = "can't open " + zip_path; return false; }
    std::vector<Entry> list;
    if (fseeko(zf.f, 0, SEEK_END) != 0) { err = "the zip can't be read"; return false; }
    uint64_t len = (uint64_t)ftello(zf.f);
    if (!entries([&](uint64_t at, void* b, size_t n) { return read_at(zf.f, at, b, n); }, len, list, err)) return false;
    const Entry* e = nullptr;
    for (const Entry& x : list)
        if (x.name == name) e = &x;
    if (!e) {
        err = "the build has no " + name + " in it";
        if (!list.empty()) err += " (it has " + list[0].name + (list.size() > 1 ? ", ..." : "") + ")";
        return false;
    }
    if (e->flags & 1) { err = name + " is encrypted in the zip"; return false; }
    if (e->method != 0 && e->method != 8) { err = name + " is packed in a way this can't unpack (" + std::to_string(e->method) + ")"; return false; }
    uint8_t lh[30];
    if (!read_at(zf.f, e->header, lh, 30) || le32(lh) != 0x04034b50) { err = "the zip's entry for " + name + " is damaged"; return false; }
    uint64_t data_at = e->header + 30 + le16(lh + 26) + le16(lh + 28);
    if (fseeko(zf.f, (off_t)data_at, SEEK_SET) != 0) { err = "the zip can't be read"; return false; }

    std::string part = out_path + ".part";
    File out(fopen(part.c_str(), "wb"));
    if (!out.f) { err = "can't write " + part; return false; }
    std::vector<uint8_t> in(64 * 1024), buf(256 * 1024);
    uint64_t left = e->packed, wrote = 0;
    uLong crc = crc32(0, nullptr, 0);
    auto put = [&](const uint8_t* p, size_t n) {
        if (wrote + n > e->size) { err = name + " unpacks bigger than the zip says"; return false; }
        if (fwrite(p, 1, n, out.f) != n) { err = "the SD card didn't take all of " + part; return false; }
        crc = crc32(crc, p, (uInt)n);
        wrote += n;
        return true;
    };
    bool ok = true;
    if (e->method == 0) {
        while (ok && left) {
            size_t n = (size_t)std::min<uint64_t>(left, in.size());
            if (fread(in.data(), 1, n, zf.f) != n) { err = "the zip ends early"; ok = false; break; }
            left -= n;
            ok = put(in.data(), n);
        }
    } else {
        z_stream z{};
        if (inflateInit2(&z, -MAX_WBITS) != Z_OK) { err = "zlib didn't start"; ok = false; }
        int zr = Z_OK;
        while (ok && zr != Z_STREAM_END) {
            if (z.avail_in == 0) {
                if (!left) { err = "the zip ends early"; ok = false; break; }
                size_t n = (size_t)std::min<uint64_t>(left, in.size());
                if (fread(in.data(), 1, n, zf.f) != n) { err = "the zip ends early"; ok = false; break; }
                left -= n;
                z.next_in = in.data();
                z.avail_in = (uInt)n;
            }
            z.next_out = buf.data();
            z.avail_out = (uInt)buf.size();
            zr = inflate(&z, Z_NO_FLUSH);
            if (zr != Z_OK && zr != Z_STREAM_END) {
                err = (name + " won't unpack: ") + (z.msg ? z.msg : "zlib error " + std::to_string(zr));
                ok = false;
                break;
            }
            ok = put(buf.data(), buf.size() - z.avail_out);
        }
        inflateEnd(&z);
    }
    bool closed = out.close();
    if (ok && !closed) { err = "the SD card didn't take all of " + part; ok = false; }
    if (ok && wrote != e->size) { err = name + " unpacked to " + std::to_string(wrote) + " bytes, not " + std::to_string(e->size); ok = false; }
    if (ok && (uint32_t)crc != e->crc) { err = name + " doesn't unpack to what was packed (its CRC-32 differs)"; ok = false; }
    if (ok && !is_nro(part)) { err = "what unpacked isn't a Switch app (no NRO header)"; ok = false; }
    if (!ok) { remove(part.c_str()); return false; }
    remove(out_path.c_str());
    if (rename(part.c_str(), out_path.c_str()) != 0) { err = "can't rename " + part; remove(part.c_str()); return false; }
    return true;
}

std::string nro_version(const std::string& path) {
    File f(fopen(path.c_str(), "rb"));
    uint8_t h[0x80];
    if (!f.f || fread(h, 1, sizeof h, f.f) != sizeof h || memcmp(h + 0x10, "NRO0", 4) != 0) return "";
    // After the NRO (its size at 0x18) come its assets: "ASET", then the
    // icon's offset and size, then the NACP's, from the start of the assets.
    uint64_t aset = le32(h + 0x18);
    uint8_t a[0x38];
    if (!read_at(f.f, aset, a, sizeof a) || memcmp(a, "ASET", 4) != 0) return "";
    uint64_t nacp = le64(a + 0x18), nacp_size = le64(a + 0x20);
    if (nacp_size < 0x4000) return "";
    char v[0x11] = {};
    // The NACP's display version: 16 bytes at 0x3060.
    if (!read_at(f.f, aset + nacp + 0x3060, v, 0x10)) return "";
    return v;
}

bool install(const std::string& new_path, const std::string& target, std::string& err) {
    if (!is_nro(new_path)) { err = new_path + " isn't a Switch app"; return false; }
    std::string old = target + ".old";
    remove(old.c_str());
    FILE* had = fopen(target.c_str(), "rb");
    bool exists = had != nullptr;
    if (had) fclose(had);
    if (exists && rename(target.c_str(), old.c_str()) != 0) { err = "can't move " + target + " aside"; return false; }
    if (rename(new_path.c_str(), target.c_str()) != 0) {
        err = "can't put the new OpenCodeNX.nro in place";
        if (exists) rename(old.c_str(), target.c_str());
        return false;
    }
    if (exists) remove(old.c_str());
    return true;
}

// ---- fetch_nro: the zip in memory, several parts at once --------------------

namespace {

// The zip as it comes in: its bytes [0, ready) are all there.
struct Mem {
    struct Part { uint64_t begin, end; };
    std::vector<uint8_t> data;
    std::vector<Part> parts;   // what's left to download, in order
    std::vector<bool> done;
    size_t prefix = 0;         // parts done from the first
    uint64_t start = 0;        // bytes there before the parts (the first answer's)
    uint64_t ready = 0;
    bool failed = false;
    std::string error;
    std::mutex mu;
    std::condition_variable cv;
    std::atomic<uint64_t> got{0};   // bytes received, for the bar
    std::atomic<size_t> next{0};    // the next part a connection takes
    std::atomic<bool> stop{false};

    // Waits until [0, need) is there; false when it never will be.
    bool wait(uint64_t need) {
        if (need > data.size()) return false;
        std::unique_lock<std::mutex> lk(mu);
        cv.wait(lk, [&] { return ready >= need || failed; });
        return ready >= need;
    }
    uint64_t have() { std::lock_guard<std::mutex> g(mu); return ready; }
    bool broken() { std::lock_guard<std::mutex> g(mu); return failed; }
    void fail(const std::string& why) {
        std::lock_guard<std::mutex> g(mu);
        if (!failed) error = why;
        failed = true;
        cv.notify_all();
    }
    void set_ready(uint64_t n) {   // the one-connection way
        std::lock_guard<std::mutex> g(mu);
        ready = std::max(ready, n);
        cv.notify_all();
    }
    void finished(size_t i) {
        std::lock_guard<std::mutex> g(mu);
        done[i] = true;
        while (prefix < done.size() && done[prefix]) prefix++;
        ready = prefix ? parts[prefix - 1].end : start;
        cv.notify_all();
    }
};

// One answer, written into Mem at its place.
struct Into {
    explicit Into(Mem* m) : m(m) {}
    Mem* m;
    uint64_t at = 0, end = 0;
    long status = 0;
    uint64_t total = 0;          // from Content-Range
    bool whole = false;          // 200: the server sent the whole zip
    bool too_big = false;
    std::string error_body;
    const std::function<bool(uint64_t, uint64_t)>* progress = nullptr;
};

size_t into_header(char* p, size_t sz, size_t n, void* ud) {
    Into* r = (Into*)ud;
    size_t len = sz * n;
    std::string h(p, len);
    if (h.compare(0, 5, "HTTP/") == 0) {
        size_t sp = h.find(' ');
        r->status = sp == std::string::npos ? 0 : strtol(h.c_str() + sp + 1, nullptr, 10);
        r->error_body.clear();
    } else if (len > 14 && strncasecmp(p, "content-range:", 14) == 0) {
        size_t slash = h.rfind('/');
        if (slash != std::string::npos) r->total = strtoull(h.c_str() + slash + 1, nullptr, 10);
    }
    return len;
}

size_t into_data(char* p, size_t sz, size_t n, void* ud) {
    Into* r = (Into*)ud;
    size_t len = sz * n;
    if (r->status >= 400 || (r->status != 200 && r->status != 206)) {
        if (r->error_body.size() < 4096) r->error_body.append(p, len);
        return len;
    }
    if (r->status == 200 && r->at == 0 && !r->whole) {   // ranges not taken: all of it comes here
        r->whole = true;
        r->end = r->m->data.size();
    }
    if (r->status == 206 && !r->total) return 0;
    if (r->at + len > r->end) { r->too_big = r->whole; return 0; }
    memcpy(&r->m->data[r->at], p, len);
    r->at += len;
    r->m->got += len;
    if (r->whole) r->m->set_ready(r->at);
    return len;
}

int into_progress(void* ud, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    Into* r = (Into*)ud;
    if (r->m->stop || r->m->broken()) return 1;
    if (r->progress && *r->progress && !(*r->progress)(r->m->got, r->m->data.size())) { r->m->stop = true; return 1; }
    return 0;
}

// TLS sessions and addresses shared by the connections: the others skip
// most of the first one's handshake.
struct Share {
    CURLSH* sh = curl_share_init();
    std::mutex mu[CURL_LOCK_DATA_LAST];
    Share() {
        if (!sh) return;
        curl_share_setopt(sh, CURLSHOPT_LOCKFUNC, +[](CURL*, curl_lock_data d, curl_lock_access, void* u) { ((Share*)u)->mu[d].lock(); });
        curl_share_setopt(sh, CURLSHOPT_UNLOCKFUNC, +[](CURL*, curl_lock_data d, void* u) { ((Share*)u)->mu[d].unlock(); });
        curl_share_setopt(sh, CURLSHOPT_USERDATA, this);
        curl_share_setopt(sh, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
        curl_share_setopt(sh, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
    }
    ~Share() { if (sh) curl_share_cleanup(sh); }
};

void ask(Curl& h, Into& r, const std::string& range) {
    curl_easy_setopt(h.c, CURLOPT_RANGE, range.c_str());
    curl_easy_setopt(h.c, CURLOPT_WRITEFUNCTION, into_data);
    curl_easy_setopt(h.c, CURLOPT_WRITEDATA, &r);
    curl_easy_setopt(h.c, CURLOPT_HEADERFUNCTION, into_header);
    curl_easy_setopt(h.c, CURLOPT_HEADERDATA, &r);
    curl_easy_setopt(h.c, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h.c, CURLOPT_XFERINFOFUNCTION, into_progress);
    curl_easy_setopt(h.c, CURLOPT_XFERINFODATA, &r);
    curl_easy_setopt(h.c, CURLOPT_BUFFERSIZE, 256L * 1024);
}

std::string range_of(uint64_t a, uint64_t b) { return std::to_string(a) + "-" + std::to_string(b - 1); }

// One connection: takes parts until none are left, each asked again from
// where it stopped when it breaks.
void connection(Mem& m, const Source& src, const std::string& url, Share& share, const Fetch& opt, int w) {
    if (opt.on_thread) opt.on_thread(w);
    Curl h;
    if (!h.c) { m.fail("curl didn't start"); return; }
    setup(h, src, url, false);
    if (share.sh) curl_easy_setopt(h.c, CURLOPT_SHARE, share.sh);
    for (size_t i; !m.stop && (i = m.next++) < m.parts.size();) {
        Into r(&m);
        r.at = m.parts[i].begin;
        r.end = m.parts[i].end;
        for (int tries = 0; r.at < r.end;) {
            if (m.stop || m.broken()) return;
            r.status = 0;
            r.total = 0;
            ask(h, r, range_of(r.at, r.end));
            CURLcode rc = curl_easy_perform(h.c);
            if (m.stop || m.broken()) return;
            if (r.at >= r.end) break;
            if (r.status != 206 && r.status != 0 && !(r.status >= 500 || r.status == 429 || r.status == 408)) {
                m.fail(r.status == 200 ? "the server stopped sending parts of the zip" : "the download answered " + std::to_string(r.status));
                return;
            }
            if (++tries > opt.retries) {
                m.fail(std::string("the download broke: ") + (rc == CURLE_OK ? "the server sent less than asked" : curl_easy_strerror(rc)));
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(250 << std::min(tries, 4)));
        }
        m.finished(i);
    }
}

// OpenCodeNX.nro unpacked as the zip comes in, when it's the zip's first
// entry and deflated (GitHub's are): checked against the central directory
// once the zip is all there.
struct Stream {
    bool tried = false, ok = false;
    uint32_t crc = 0;
    uint64_t wrote = 0, packed = 0;
    std::string err;
};

void unpack_stream(Mem& m, const std::string& part, const std::string& name, Stream& s) {
    const uint8_t* d = m.data.data();
    if (!m.wait(30) || le32(d) != 0x04034b50) return;
    uint16_t flags = le16(d + 6), method = le16(d + 8);
    size_t name_len = le16(d + 26), extra_len = le16(d + 28);
    if (!m.wait(30 + name_len + extra_len)) return;
    if (std::string((const char*)d + 30, name_len) != name || (flags & 1) || method != 8) return;
    s.tried = true;
    File out(fopen(part.c_str(), "wb"));
    if (!out.f) { s.err = "can't write " + part; return; }
    z_stream z{};
    if (inflateInit2(&z, -MAX_WBITS) != Z_OK) { s.err = "zlib didn't start"; return; }
    std::vector<uint8_t> buf(1u << 20);   // the SD card writes big pieces fastest
    uLong crc = crc32(0, nullptr, 0);
    uint64_t pos = 30 + name_len + extra_len;
    int zr = Z_OK;
    while (zr != Z_STREAM_END) {
        if (z.avail_in == 0) {
            if (!m.wait(pos + 1)) { s.err = m.broken() ? "" : "the zip ends early"; break; }
            uint64_t n = std::min<uint64_t>(m.have() - pos, 1u << 24);
            z.next_in = (Bytef*)d + pos;
            z.avail_in = (uInt)n;
            pos += n;
        }
        z.next_out = buf.data();
        z.avail_out = (uInt)buf.size();
        zr = inflate(&z, Z_NO_FLUSH);
        if (zr != Z_OK && zr != Z_STREAM_END) {
            s.err = (name + " won't unpack: ") + (z.msg ? z.msg : "zlib error " + std::to_string(zr));
            break;
        }
        size_t n = buf.size() - z.avail_out;
        if (n && fwrite(buf.data(), 1, n, out.f) != n) { s.err = "the SD card didn't take all of " + part; break; }
        crc = crc32(crc, buf.data(), (uInt)n);
        s.wrote += n;
    }
    s.packed = z.total_in;
    inflateEnd(&z);
    if (!out.close() && s.err.empty()) s.err = "the SD card didn't take all of " + part;
    s.crc = (uint32_t)crc;
    s.ok = zr == Z_STREAM_END && s.err.empty();
}

}  // namespace

bool fetch_nro(const Source& src, const std::string& url, uint64_t size, const std::string& sha256,
               const std::string& out_path, const std::function<bool(uint64_t, uint64_t)>& progress,
               std::string& err, const Fetch& opt) {
    err.clear();
    const std::string& name = opt.entry;
    if (!size || size > (512u << 20)) {   // unknown or too big for memory: through the SD card
        std::string zip = out_path + ".zip";
        bool ok = download(src, url, zip, size, sha256, progress, err) && unpack_nro(zip, out_path, err, name);
        remove(zip.c_str());
        return ok;
    }
    Mem m;
    m.data.resize((size_t)size);
    std::string part = out_path + ".part";
    Stream s;
    std::thread unpacker([&] { unpack_stream(m, part, name, s); });
    Share share;
    std::string api = src.api + "/repos/";
    bool github = url.compare(0, api.size(), api) == 0;

    // The first piece: where the zip really is (GitHub and nightly.link send
    // it on to GitHub's storage) and whether it comes in parts.
    std::string where = url;
    Into first(&m);
    first.end = std::min<uint64_t>(size, std::min<uint64_t>(opt.chunk, 256u << 10));
    first.progress = &progress;
    CURLcode rc = CURLE_OK;
    {
        Curl h;
        if (!h.c) m.fail("curl didn't start");
        else {
            setup(h, src, url, github);
            if (share.sh) curl_easy_setopt(h.c, CURLOPT_SHARE, share.sh);
            ask(h, first, range_of(0, first.end));
            rc = curl_easy_perform(h.c);
            char* eff = nullptr;
            if (curl_easy_getinfo(h.c, CURLINFO_EFFECTIVE_URL, &eff) == CURLE_OK && eff) where = eff;
        }
    }
    if (m.stop) m.fail("stopped");
    else if (is_proxy(src, url) && (first.status >= 500 || (first.status == 0 && rc != CURLE_OK)))
        m.fail(proxy_says(first.status, rc));
    else if (first.status >= 400) {
        std::string e = github ? github_says(first.status, first.error_body) : "the download answered " + std::to_string(first.status);
        if (!github && first.status == 404) e += " (the build may have expired; try again)";
        m.fail(e);
    } else if (first.status == 206 && first.total != size)
        m.fail("the download is " + mb(first.total) + ", not the " + mb(size) + " GitHub said");
    else if (first.whole) {
        if (first.too_big) m.fail("the download is bigger than GitHub said (" + mb(size) + ")");
        else if (rc != CURLE_OK) m.fail(std::string("the download broke: ") + curl_easy_strerror(rc));
        else if (first.at != size) m.fail("the download stopped at " + mb(first.at) + " of " + mb(size));
    } else if (first.status != 206 || first.at != first.end)
        m.fail(rc != CURLE_OK ? std::string("the download broke: ") + curl_easy_strerror(rc) : "the download answered " + std::to_string(first.status));
    else {
        // The rest, in parts, over several connections.
        m.start = first.end;
        for (uint64_t a = first.end; a < size; a += opt.chunk) m.parts.push_back({a, std::min(size, a + opt.chunk)});
        m.done.assign(m.parts.size(), false);
        m.set_ready(first.end);
        std::vector<std::thread> conns;
        int n = (int)std::min<size_t>(std::max(1, opt.connections), m.parts.size());
        for (int w = 0; w < n; w++) conns.emplace_back(connection, std::ref(m), std::cref(src), std::cref(where), std::ref(share), std::cref(opt), w);
        while (true) {
            {
                std::unique_lock<std::mutex> lk(m.mu);
                m.cv.wait_for(lk, std::chrono::milliseconds(100), [&] { return m.failed || m.ready == size; });
                if (m.failed || m.ready == size) break;
            }
            if (progress && !progress(m.got, size)) { m.stop = true; m.fail("stopped"); }
        }
        for (auto& t : conns) t.join();
    }
    if (!m.broken() && progress) progress(m.got, size);
    if (!m.broken() && !sha256.empty() && oc::sha256_hex(std::string_view((const char*)m.data.data(), m.data.size())) != sha256)
        m.fail("the download doesn't match the build GitHub made (its SHA-256 differs)");
    if (m.broken()) {
        unpacker.join();
        remove(part.c_str());
        err = m.error;
        return false;
    }
    unpacker.join();

    // Checked against the zip's central directory, which came last.
    std::vector<Entry> list;
    auto read = [&](uint64_t at, void* b, size_t n) {
        if (at > size || n > size - at) return false;
        memcpy(b, &m.data[(size_t)at], n);
        return true;
    };
    if (!s.tried) {
        // Not the usual zip: unpacked the usual way, from the SD card.
        remove(part.c_str());
        std::string zip = out_path + ".zip";
        File f(fopen(zip.c_str(), "wb"));
        bool ok = f.f && fwrite(m.data.data(), 1, m.data.size(), f.f) == m.data.size() && f.close();
        if (!ok) err = "can't write " + zip;
        else ok = unpack_nro(zip, out_path, err, name);
        remove(zip.c_str());
        return ok;
    }
    const Entry* e = nullptr;
    if (s.ok && entries(read, size, list, err))
        for (const Entry& x : list)
            if (x.name == name && x.header == 0) e = &x;
    if (!s.ok) err = s.err.empty() ? name + " won't unpack" : s.err;
    else if (!err.empty()) {}
    else if (!e) err = "the zip's entry for " + name + " is damaged";
    else if (e->size != s.wrote) err = name + " unpacked to " + std::to_string(s.wrote) + " bytes, not " + std::to_string(e->size);
    else if (e->crc != s.crc) err = name + " doesn't unpack to what was packed (its CRC-32 differs)";
    else if (e->packed != s.packed) err = "the zip's entry for " + name + " is damaged";
    else if (!is_nro(part)) err = "what unpacked isn't a Switch app (no NRO header)";
    if (err.empty()) {
        remove(out_path.c_str());
        if (rename(part.c_str(), out_path.c_str()) != 0) err = "can't rename " + part;
    }
    if (!err.empty()) { remove(part.c_str()); return false; }
    return true;
}

}  // namespace devinstaller
