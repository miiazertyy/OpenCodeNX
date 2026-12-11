// nxsh_curl.cpp — curl: libcurl's command line, as curl(1) has it. The
// options people use (-X -H -d -F -G -o -O -J -L -I -i -u -b -c -k -s -S -f
// -w -A -e -m -C -r -T -v -D -x and their long forms), curl's exit codes
// (libcurl's error numbers) and messages, -w's variables, -v's trace and
// the progress meter. Each URL is one transfer, as curl makes it.
#include <curl/curl.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

#include "http.hpp"
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_tty.hpp"
#include "updater.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {
namespace {

enum Id {
    O_REQUEST = 1, O_HEADER, O_DATA, O_DATA_RAW, O_DATA_BIN, O_DATA_URLENC, O_JSON, O_FORM, O_FORM_STR, O_GET, O_OUTPUT,
    O_REMOTE_NAME, O_REMOTE_ALL, O_REMOTE_HEADER, O_CREATE_DIRS, O_OUTPUT_DIR, O_LOCATION, O_MAX_REDIRS, O_HEAD, O_INCLUDE,
    O_USER, O_BASIC, O_DIGEST, O_ANYAUTH, O_COOKIE, O_JAR, O_JUNK, O_INSECURE, O_SILENT, O_SHOW_ERROR, O_FAIL, O_FAIL_BODY,
    O_WRITE_OUT, O_UA, O_REFERER, O_MAX_TIME, O_CONNECT_TIMEOUT, O_CONTINUE, O_RANGE, O_UPLOAD, O_VERBOSE, O_DUMP_HEADER,
    O_PROXY, O_NOPROXY, O_BAR, O_NO_METER, O_VERSION, O_HELP, O_URL, O_COMPRESSED, O_RETRY, O_RETRY_DELAY, O_CACERT,
    O_RESOLVE, O_HTTP10, O_HTTP11, O_HTTP2, O_LIMIT_RATE, O_PATH_AS_IS, O_OAUTH2, O_RAW, O_MAX_FILESIZE, O_IGNORE
};

struct Def {
    const char* lng;
    char shrt;
    bool arg;
    int id;
};

const Def kDefs[] = {
    {"request", 'X', true, O_REQUEST},          {"header", 'H', true, O_HEADER},
    {"data", 'd', true, O_DATA},                {"data-ascii", 0, true, O_DATA},
    {"data-raw", 0, true, O_DATA_RAW},          {"data-binary", 0, true, O_DATA_BIN},
    {"data-urlencode", 0, true, O_DATA_URLENC}, {"json", 0, true, O_JSON},
    {"form", 'F', true, O_FORM},                {"form-string", 0, true, O_FORM_STR},
    {"get", 'G', false, O_GET},                 {"output", 'o', true, O_OUTPUT},
    {"remote-name", 'O', false, O_REMOTE_NAME}, {"remote-name-all", 0, false, O_REMOTE_ALL},
    {"remote-header-name", 'J', false, O_REMOTE_HEADER},
    {"create-dirs", 0, false, O_CREATE_DIRS},   {"output-dir", 0, true, O_OUTPUT_DIR},
    {"location", 'L', false, O_LOCATION},       {"max-redirs", 0, true, O_MAX_REDIRS},
    {"head", 'I', false, O_HEAD},               {"include", 'i', false, O_INCLUDE},
    {"user", 'u', true, O_USER},                {"basic", 0, false, O_BASIC},
    {"digest", 0, false, O_DIGEST},             {"anyauth", 0, false, O_ANYAUTH},
    {"cookie", 'b', true, O_COOKIE},            {"cookie-jar", 'c', true, O_JAR},
    {"junk-session-cookies", 'j', false, O_JUNK},
    {"insecure", 'k', false, O_INSECURE},       {"silent", 's', false, O_SILENT},
    {"show-error", 'S', false, O_SHOW_ERROR},   {"fail", 'f', false, O_FAIL},
    {"fail-with-body", 0, false, O_FAIL_BODY},  {"write-out", 'w', true, O_WRITE_OUT},
    {"user-agent", 'A', true, O_UA},            {"referer", 'e', true, O_REFERER},
    {"max-time", 'm', true, O_MAX_TIME},        {"connect-timeout", 0, true, O_CONNECT_TIMEOUT},
    {"continue-at", 'C', true, O_CONTINUE},     {"range", 'r', true, O_RANGE},
    {"upload-file", 'T', true, O_UPLOAD},       {"verbose", 'v', false, O_VERBOSE},
    {"dump-header", 'D', true, O_DUMP_HEADER},  {"proxy", 'x', true, O_PROXY},
    {"noproxy", 0, true, O_NOPROXY},            {"progress-bar", '#', false, O_BAR},
    {"no-progress-meter", 0, false, O_NO_METER},
    {"version", 'V', false, O_VERSION},         {"help", 'h', false, O_HELP},
    {"url", 0, true, O_URL},                    {"compressed", 0, false, O_COMPRESSED},
    {"retry", 0, true, O_RETRY},                {"retry-delay", 0, true, O_RETRY_DELAY},
    {"cacert", 0, true, O_CACERT},              {"resolve", 0, true, O_RESOLVE},
    {"http1.0", '0', false, O_HTTP10},          {"http1.1", 0, false, O_HTTP11},
    {"http2", 0, false, O_HTTP2},               {"limit-rate", 0, true, O_LIMIT_RATE},
    {"path-as-is", 0, false, O_PATH_AS_IS},     {"oauth2-bearer", 0, true, O_OAUTH2},
    {"raw", 0, false, O_RAW},                   {"max-filesize", 0, true, O_MAX_FILESIZE},
    {"no-buffer", 'N', false, O_IGNORE},        {"globoff", 'g', false, O_IGNORE},
    {"disable", 'q', false, O_IGNORE},          {"ipv4", '4', false, O_IGNORE},
    {"ipv6", '6', false, O_IGNORE},             {"tcp-nodelay", 0, false, O_IGNORE},
    {"remote-time", 'R', false, O_IGNORE},      {"styled-output", 0, false, O_IGNORE},
    {"keepalive", 0, false, O_IGNORE},          {"location-trusted", 0, false, O_LOCATION},
};

struct Conf {
    std::vector<std::string> urls, outs;   // outs: -o files and -O ("\1"), matched to the URLs in order
    std::string method, user, ua, referer, write_out, dump_header, output_dir, upload, range, cont, proxy, noproxy,
        cacert, limit_rate, oauth, jar, data;
    std::vector<std::string> headers, cookie_data, cookie_files, resolve;
    std::vector<std::pair<std::string, bool>> forms;   // a spec, and whether it is literal (--form-string)
    bool has_data = false, json = false, get = false, head = false, include = false, location = false, insecure = false,
         silent = false, show_error = false, fail = false, fail_body = false, verbose = false, compressed = false,
         remote_all = false, header_name = false, create_dirs = false, junk = false, path_as_is = false, bar = false,
         no_meter = false, raw = false, version = false, help = false;
    long auth = CURLAUTH_BASIC, max_redirs = 50, retry = 0, http_version = 0;
    double max_time = 0, connect_timeout = 0, retry_delay = 0;
    curl_off_t max_filesize = 0;
};

const char* kTry = "curl: try 'curl --help' or 'curl --manual' for more information\n";

// "@file" or "@-": the file's bytes (stdin's); otherwise the text itself.
bool at_file(Cmd& c, const std::string& spec, std::string& out) {
    if (spec.empty() || spec[0] != '@') {
        out = spec;
        return true;
    }
    std::string f = spec.substr(1);
    if (!c.read_input(f, out)) {
        c.err.clear();
        live_err(c, "Warning: Couldn't read data from file \"" + f + "\", this makes an empty POST.\n");
        out.clear();
        return false;
    }
    return true;
}

// --data-urlencode's escaping, as curl 8 does it: a space is "+".
std::string escape(const std::string& s) {
    std::string out;
    static const char* hex = "0123456789ABCDEF";
    for (unsigned char ch : s) {
        if (isalnum(ch) || ch == '-' || ch == '.' || ch == '_' || ch == '~') out += (char)ch;
        else if (ch == ' ') out += '+';
        else {
            out += '%';
            out += hex[ch >> 4];
            out += hex[ch & 15];
        }
    }
    return out;
}

void add_data(Conf& k, const std::string& part, bool json = false) {
    if (k.has_data && !json && !k.data.empty()) k.data += '&';
    k.data += part;
    k.has_data = true;
}

// Takes one option; false (and a message) when it is wrong.
bool apply(Cmd& c, Conf& k, int id, const std::string& v, bool on) {
    std::string s;
    switch (id) {
    case O_REQUEST: k.method = v; break;
    case O_HEADER:
        if (!v.empty() && v[0] == '@') {
            if (!at_file(c, v, s)) break;
            for (auto& l : split(s, '\n', false))
                if (!trim(l).empty()) k.headers.push_back(l.back() == '\r' ? l.substr(0, l.size() - 1) : l);
        } else {
            k.headers.push_back(v);
        }
        break;
    case O_DATA:
        at_file(c, v, s);
        if (!v.empty() && v[0] == '@') s.erase(std::remove_if(s.begin(), s.end(), [](char ch) { return ch == '\r' || ch == '\n'; }), s.end());
        add_data(k, s);
        break;
    case O_DATA_RAW: add_data(k, v); break;
    case O_DATA_BIN: at_file(c, v, s); add_data(k, s); break;
    case O_JSON:
        at_file(c, v, s);
        add_data(k, s, true);
        k.json = true;
        break;
    case O_DATA_URLENC: {
        size_t p = v.find('=');
        if (p == std::string::npos) p = v.find('@');
        std::string name = p == std::string::npos ? "" : v.substr(0, p), content;
        if (p != std::string::npos && v[p] == '@') at_file(c, "@" + v.substr(p + 1), content);
        else content = p == std::string::npos ? v : v.substr(p + 1);
        add_data(k, name.empty() ? escape(content) : name + "=" + escape(content));
        break;
    }
    case O_FORM: k.forms.push_back({v, false}); break;
    case O_FORM_STR: k.forms.push_back({v, true}); break;
    case O_GET: k.get = on; break;
    case O_OUTPUT: k.outs.push_back(v); break;
    case O_REMOTE_NAME: k.outs.push_back("\1"); break;
    case O_REMOTE_ALL: k.remote_all = on; break;
    case O_REMOTE_HEADER: k.header_name = on; break;
    case O_CREATE_DIRS: k.create_dirs = on; break;
    case O_OUTPUT_DIR: k.output_dir = v; break;
    case O_LOCATION: k.location = on; break;
    case O_MAX_REDIRS: k.max_redirs = atol(v.c_str()); break;
    case O_HEAD: k.head = on; break;
    case O_INCLUDE: k.include = on; break;
    case O_USER: k.user = v; break;
    case O_BASIC: k.auth = CURLAUTH_BASIC; break;
    case O_DIGEST: k.auth = CURLAUTH_DIGEST; break;
    case O_ANYAUTH: k.auth = CURLAUTH_ANY; break;
    case O_COOKIE:
        if (v.find('=') != std::string::npos) k.cookie_data.push_back(v);
        else k.cookie_files.push_back(v);
        break;
    case O_JAR: k.jar = v; break;
    case O_JUNK: k.junk = on; break;
    case O_INSECURE: k.insecure = on; break;
    case O_SILENT: k.silent = on; break;
    case O_SHOW_ERROR: k.show_error = on; break;
    case O_FAIL: k.fail = on; break;
    case O_FAIL_BODY: k.fail_body = on; break;
    case O_WRITE_OUT:
        if (!v.empty() && v[0] == '@') at_file(c, v, k.write_out);
        else k.write_out = v;
        break;
    case O_UA: k.ua = v; break;
    case O_REFERER: k.referer = v; break;
    case O_MAX_TIME: k.max_time = atof(v.c_str()); break;
    case O_CONNECT_TIMEOUT: k.connect_timeout = atof(v.c_str()); break;
    case O_CONTINUE: k.cont = v; break;
    case O_RANGE: k.range = v; break;
    case O_UPLOAD: k.upload = v; break;
    case O_VERBOSE: k.verbose = on; break;
    case O_DUMP_HEADER: k.dump_header = v; break;
    case O_PROXY: k.proxy = v; break;
    case O_NOPROXY: k.noproxy = v; break;
    case O_BAR: k.bar = on; break;
    case O_NO_METER: k.no_meter = on; break;
    case O_VERSION: k.version = true; break;
    case O_HELP: k.help = true; break;
    case O_URL: k.urls.push_back(v); break;
    case O_COMPRESSED: k.compressed = on; break;
    case O_RETRY: k.retry = atol(v.c_str()); break;
    case O_RETRY_DELAY: k.retry_delay = atof(v.c_str()); break;
    case O_CACERT: k.cacert = v; break;
    case O_RESOLVE: k.resolve.push_back(v); break;
    case O_HTTP10: k.http_version = CURL_HTTP_VERSION_1_0; break;
    case O_HTTP11: k.http_version = CURL_HTTP_VERSION_1_1; break;
    case O_HTTP2: k.http_version = CURL_HTTP_VERSION_2_0; break;
    case O_LIMIT_RATE: k.limit_rate = v; break;
    case O_PATH_AS_IS: k.path_as_is = on; break;
    case O_OAUTH2: k.oauth = v; break;
    case O_RAW: k.raw = on; break;
    case O_MAX_FILESIZE: k.max_filesize = (curl_off_t)atoll(v.c_str()); break;
    default: break;
    }
    return true;
}

// 1k, 2.5M: a size or a speed in at most 5 columns, as curl's meter shows it.
std::string max5(curl_off_t n) {
    char b[32];
    const curl_off_t K = 1024, M = K * 1024, G = M * 1024;
    if (n < 100000) snprintf(b, sizeof b, "%5lld", (long long)n);
    else if (n < 10000 * K) snprintf(b, sizeof b, "%4lldk", (long long)(n / K));
    else if (n < 100 * M) snprintf(b, sizeof b, "%2d.%dM", (int)(n / M), (int)((n % M) / (M / 10)));
    else if (n < 10000 * M) snprintf(b, sizeof b, "%4lldM", (long long)(n / M));
    else snprintf(b, sizeof b, "%2d.%dG", (int)(n / G), (int)((n % G) / (G / 10)));
    return b;
}

std::string hms(double secs) {
    long s = (long)secs;
    if (s <= 0) return "--:--:--";
    char b[48];
    if (s / 3600 <= 99) snprintf(b, sizeof b, "%2ld:%02ld:%02ld", s / 3600, s % 3600 / 60, s % 60);
    else snprintf(b, sizeof b, "%3ldd %02ldh", s / 86400, s % 86400 / 3600);
    return b;
}

struct Xfer {
    Cmd* c;
    Conf* k;
    std::string vpath;   // the output file; empty: stdout
    FILE* f = nullptr;
    bool append = false, opened = false, binary_stop = false, open_failed = false, discard = false;
    FILE* dump = nullptr;
    bool dump_out = false;   // -D -
    std::vector<std::pair<std::string, std::string>> headers;   // of the last response
    std::string disposition;   // its Content-Disposition file name
    curl_off_t written = 0;

    bool open() {
        if (opened) return f != nullptr || vpath.empty();
        opened = true;
        if (vpath.empty()) return true;
        if (k->header_name && !disposition.empty()) vpath = vfs::normalize(vfs::dirname(vpath), disposition);
        if (k->create_dirs) vfs::mkdirs(vfs::dirname(vpath));
        c->before_write(vpath);
        f = fopen(vfs::real(vpath).c_str(), append ? "ab" : "wb");
        if (!f) {
            live_err(*c, "Warning: Failed to open the file " + vpath + ": " + strerror(errno) + "\n");
            open_failed = true;
        }
        return f != nullptr;
    }
    bool write(const char* p, size_t n) {
        if (discard) {
            written += (curl_off_t)n;
            return true;
        }
        if (!open()) return false;
        if (f) {
            if (fwrite(p, 1, n, f) != n) return false;
        } else {
            live_out(*c).append(p, n);
            c->flush();
        }
        written += (curl_off_t)n;
        return true;
    }
    void close() {
        if (f) fclose(f);
        f = nullptr;
        if (dump) fclose(dump);
        dump = nullptr;
    }
};

size_t on_body(char* p, size_t sz, size_t n, void* u) {
    Xfer* x = (Xfer*)u;
    size_t len = sz * n;
    if (x->vpath.empty() && !x->discard && x->c->tty && x->written == 0 && vfs::looks_binary(std::string(p, std::min<size_t>(len, 4096)))) {
        x->binary_stop = true;
        return 0;
    }
    return x->write(p, len) ? len : 0;
}

size_t on_header(char* p, size_t sz, size_t n, void* u) {
    Xfer* x = (Xfer*)u;
    size_t len = sz * n;
    std::string line(p, len);
    if (starts_with(line, "HTTP/")) {
        x->headers.clear();
    } else {
        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            std::string name = trim(line.substr(0, colon)), value = trim(line.substr(colon + 1));
            x->headers.emplace_back(name, value);
            if (to_lower(name) == "content-disposition") {
                size_t f = to_lower(value).find("filename=");
                if (f != std::string::npos) {
                    std::string fn = trim(value.substr(f + 9));
                    if (!fn.empty() && fn[0] == '"') fn = fn.substr(1, fn.find('"', 1) == std::string::npos ? std::string::npos : fn.find('"', 1) - 1);
                    else fn = fn.substr(0, fn.find(';'));
                    fn = vfs::basename(fn);
                    if (!fn.empty()) x->disposition = fn;
                }
            }
        }
    }
    if (x->dump) fwrite(p, 1, len, x->dump);
    if (x->dump_out) live_out(*x->c).append(p, len);
    if (x->k->include || x->k->head) {
        if (!x->write(p, len)) return 0;
    }
    return len;
}

int on_progress(void* u, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return ((Xfer*)u)->c->alive() ? 0 : 1;
}

int on_debug(CURL*, curl_infotype type, char* data, size_t size, void* u) {
    Xfer* x = (Xfer*)u;
    std::string s(data, size), out;
    switch (type) {
    case CURLINFO_TEXT: out = "* " + s; break;
    case CURLINFO_HEADER_OUT:
    case CURLINFO_HEADER_IN:
        for (auto& l : split(s, '\n', false)) out += std::string(type == CURLINFO_HEADER_OUT ? "> " : "< ") + l + "\n";
        break;
    case CURLINFO_DATA_IN:
        if (!x->c->tty) out = "{ [" + std::to_string(size) + " bytes data]\n";
        break;
    case CURLINFO_DATA_OUT:
        if (!x->c->tty) out = "} [" + std::to_string(size) + " bytes data]\n";
        break;
    default: break;
    }
    if (!out.empty()) live_err(*x->c, out);
    return 0;
}

std::string info_str(CURL* h, CURLINFO i) {
    char* s = nullptr;
    curl_easy_getinfo(h, i, &s);
    return s ? s : "";
}
long info_long(CURL* h, CURLINFO i) {
    long v = 0;
    curl_easy_getinfo(h, i, &v);
    return v;
}
double info_double(CURL* h, CURLINFO i) {
    double v = 0;
    curl_easy_getinfo(h, i, &v);
    return v;
}
curl_off_t info_off(CURL* h, CURLINFO i) {
    curl_off_t v = 0;
    curl_easy_getinfo(h, i, &v);
    return v;
}

// -w: %{variable}, %header{name}, %%, and \n \r \t \\.
void write_out(Cmd& c, CURL* h, const Xfer& x, const std::string& fmt, const std::string& url, int code, const char* errbuf) {
    std::string out, err;
    std::string* to = &out;
    auto num = [](curl_off_t v) { return std::to_string((long long)v); };
    auto secs = [](double v) {
        char b[32];
        snprintf(b, sizeof b, "%.6f", v);
        return std::string(b);
    };
    for (size_t i = 0; i < fmt.size(); i++) {
        char ch = fmt[i];
        if (ch == '\\' && i + 1 < fmt.size()) {
            char e = fmt[++i];
            *to += e == 'n' ? '\n' : e == 'r' ? '\r' : e == 't' ? '\t' : e == '\\' ? '\\' : e;
            if (e != 'n' && e != 'r' && e != 't' && e != '\\') to->insert(to->size() - 1, "\\");
            continue;
        }
        if (ch != '%') {
            *to += ch;
            continue;
        }
        if (i + 1 < fmt.size() && fmt[i + 1] == '%') {
            *to += '%';
            i++;
            continue;
        }
        bool hdr = fmt.compare(i + 1, 7, "header{") == 0;
        if (!hdr && (i + 1 >= fmt.size() || fmt[i + 1] != '{')) {
            *to += ch;
            continue;
        }
        size_t open = i + (hdr ? 7 : 1), close = fmt.find('}', open);
        if (close == std::string::npos) {
            *to += fmt.substr(i);
            break;
        }
        std::string v = fmt.substr(open + 1, close - open - 1);
        i = close;
        if (hdr) {
            std::string want = to_lower(v), got;
            for (auto& kv : x.headers)
                if (to_lower(kv.first) == want) got += (got.empty() ? "" : ", ") + kv.second;
            *to += got;
            continue;
        }
        if (v == "http_code" || v == "response_code") {
            char b[8];
            snprintf(b, sizeof b, "%03ld", info_long(h, CURLINFO_RESPONSE_CODE));
            *to += b;
        } else if (v == "http_connect") {
            char b[8];
            snprintf(b, sizeof b, "%03ld", info_long(h, CURLINFO_HTTP_CONNECTCODE));
            *to += b;
        } else if (v == "http_version") {
            long hv = info_long(h, CURLINFO_HTTP_VERSION);
            *to += hv == CURL_HTTP_VERSION_1_0 ? "1" : hv == CURL_HTTP_VERSION_1_1 ? "1.1" : hv == CURL_HTTP_VERSION_2_0 ? "2" : hv == 30 ? "3" : "0";
        } else if (v == "size_download") *to += num(info_off(h, CURLINFO_SIZE_DOWNLOAD_T));
        else if (v == "size_upload") *to += num(info_off(h, CURLINFO_SIZE_UPLOAD_T));
        else if (v == "size_header") *to += num(info_long(h, CURLINFO_HEADER_SIZE));
        else if (v == "size_request") *to += num(info_long(h, CURLINFO_REQUEST_SIZE));
        else if (v == "speed_download") *to += num(info_off(h, CURLINFO_SPEED_DOWNLOAD_T));
        else if (v == "speed_upload") *to += num(info_off(h, CURLINFO_SPEED_UPLOAD_T));
        else if (v == "time_total") *to += secs(info_double(h, CURLINFO_TOTAL_TIME));
        else if (v == "time_namelookup") *to += secs(info_double(h, CURLINFO_NAMELOOKUP_TIME));
        else if (v == "time_connect") *to += secs(info_double(h, CURLINFO_CONNECT_TIME));
        else if (v == "time_appconnect") *to += secs(info_double(h, CURLINFO_APPCONNECT_TIME));
        else if (v == "time_pretransfer") *to += secs(info_double(h, CURLINFO_PRETRANSFER_TIME));
        else if (v == "time_starttransfer") *to += secs(info_double(h, CURLINFO_STARTTRANSFER_TIME));
        else if (v == "time_redirect") *to += secs(info_double(h, CURLINFO_REDIRECT_TIME));
        else if (v == "num_redirects") *to += std::to_string(info_long(h, CURLINFO_REDIRECT_COUNT));
        else if (v == "num_connects") *to += std::to_string(info_long(h, CURLINFO_NUM_CONNECTS));
        else if (v == "url_effective") *to += info_str(h, CURLINFO_EFFECTIVE_URL);
        else if (v == "url") *to += url;
        else if (v == "redirect_url") *to += info_str(h, CURLINFO_REDIRECT_URL);
        else if (v == "content_type") *to += info_str(h, CURLINFO_CONTENT_TYPE);
        else if (v == "remote_ip") *to += info_str(h, CURLINFO_PRIMARY_IP);
        else if (v == "remote_port") *to += std::to_string(info_long(h, CURLINFO_PRIMARY_PORT));
        else if (v == "local_ip") *to += info_str(h, CURLINFO_LOCAL_IP);
        else if (v == "local_port") *to += std::to_string(info_long(h, CURLINFO_LOCAL_PORT));
        else if (v == "ssl_verify_result") *to += std::to_string(info_long(h, CURLINFO_SSL_VERIFYRESULT));
        else if (v == "scheme") *to += info_str(h, CURLINFO_SCHEME);
        else if (v == "filename_effective") *to += x.vpath;
        else if (v == "exitcode") *to += std::to_string(code);
        else if (v == "errormsg") *to += code ? (*errbuf ? errbuf : curl_easy_strerror((CURLcode)code)) : "";
        else if (v == "method") *to += x.k->method.empty() ? (x.k->head ? "HEAD" : x.k->has_data || !x.k->forms.empty() ? "POST" : !x.k->upload.empty() ? "PUT" : "GET") : x.k->method;
        else if (v == "stderr") to = &err;
        else if (v == "stdout") to = &out;
        else *to += "%{" + v + "}";
    }
    if (!out.empty()) {
        live_out(c) += out;
        c.flush();
    }
    if (!err.empty()) live_err(c, err);
}

std::string unpercent(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            out += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::string remote_name(const std::string& url) {
    std::string u = url.substr(0, url.find_first_of("?#"));
    size_t scheme = u.find("://");
    std::string path = scheme == std::string::npos ? u : u.substr(scheme + 3);
    size_t slash = path.find('/');
    if (slash == std::string::npos) return "";
    return path.substr(path.rfind('/') + 1);
}

int transfer(Cmd& c, Conf& k, std::string url, const std::string& out_spec) {
    Xfer x;
    x.c = &c;
    x.k = &k;
    if (out_spec == "\1") {
        std::string name = remote_name(url);
        if (name.empty() && !k.header_name) {
            if (!k.silent || k.show_error) live_err(c, "curl: Remote file name has no length!\n");
            return 23;
        }
        if (name.empty()) name = "curl_response";
        x.vpath = c.path(k.output_dir.empty() ? name : k.output_dir + "/" + name);
    } else if (out_spec == "/dev/null") {
        x.discard = true;
    } else if (!out_spec.empty() && out_spec != "-" && out_spec != "/dev/stdout") {
        x.vpath = c.path(k.output_dir.empty() || out_spec[0] == '/' ? out_spec : k.output_dir + "/" + out_spec);
    }
    if (k.get && k.has_data) {
        url += (url.find('?') == std::string::npos ? "?" : "&") + k.data;
    }
    curl_off_t resume = -1;
    if (!k.cont.empty()) {
        if (k.cont == "-") {
            vfs::Stat st = x.vpath.empty() ? vfs::Stat() : vfs::stat(x.vpath);
            resume = st.exists ? (curl_off_t)st.size : 0;
        } else {
            resume = (curl_off_t)atoll(k.cont.c_str());
        }
        x.append = resume > 0;
    }
    if (!k.dump_header.empty()) {
        if (k.dump_header == "-") x.dump_out = true;
        else {
            std::string dp = c.path(k.dump_header);
            if (k.create_dirs) vfs::mkdirs(vfs::dirname(dp));
            c.before_write(dp);
            x.dump = fopen(vfs::real(dp).c_str(), "wb");
        }
    }

    // file:// is the SD card, as everywhere in nxsh.
    if (starts_with(to_lower(url), "file://")) {
        std::string path = url.substr(7), data;
        if (starts_with(path, "localhost/")) path = path.substr(9);
        if (!c.read_input(c.path(unpercent(path)), data)) {
            c.err.clear();
            if (!k.silent || k.show_error) live_err(c, "curl: (37) Couldn't open file " + path + "\n");
            x.close();
            return 37;
        }
        bool ok = x.write(data.data(), data.size());
        x.close();
        return ok ? 0 : 23;
    }
    CURL* h = curl_easy_init();
    if (!h) return 2;
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http,https,ftp,ftps");
    curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS_STR, "http,https,ftp,ftps");
#else
    curl_easy_setopt(h, CURLOPT_PROTOCOLS, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS | CURLPROTO_FTP | CURLPROTO_FTPS));
    curl_easy_setopt(h, CURLOPT_REDIR_PROTOCOLS, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS | CURLPROTO_FTP | CURLPROTO_FTPS));
#endif
    char errbuf[CURL_ERROR_SIZE] = {0};
    std::string ua = k.ua.empty() ? std::string("curl/") + curl_version_info(CURLVERSION_NOW)->version + " (OpenCodeNX nxsh)" : k.ua;
    curl_easy_setopt(h, CURLOPT_URL, url.c_str());
    curl_easy_setopt(h, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_USERAGENT, ua.c_str());
    curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &x);
    curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(h, CURLOPT_HEADERDATA, &x);
    curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(h, CURLOPT_XFERINFODATA, &x);
    curl_easy_setopt(h, CURLOPT_TCP_KEEPALIVE, 1L);
    if (k.verbose) {
        curl_easy_setopt(h, CURLOPT_VERBOSE, 1L);
        curl_easy_setopt(h, CURLOPT_DEBUGFUNCTION, on_debug);
        curl_easy_setopt(h, CURLOPT_DEBUGDATA, &x);
    }
    bool verify = !k.insecure && http::tls_verify();
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, verify ? 1L : 0L);
    curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, verify ? 2L : 0L);
    std::string ca = k.cacert.empty() ? http::ca_file() : vfs::real(c.path(k.cacert));
    if (!ca.empty()) curl_easy_setopt(h, CURLOPT_CAINFO, ca.c_str());
    if (k.location) {
        curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(h, CURLOPT_MAXREDIRS, k.max_redirs);
    }
    if (k.max_time > 0) curl_easy_setopt(h, CURLOPT_TIMEOUT_MS, (long)(k.max_time * 1000));
    if (k.connect_timeout > 0) curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, (long)(k.connect_timeout * 1000));
    if (k.compressed) curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, "");
    if (k.raw) curl_easy_setopt(h, CURLOPT_HTTP_TRANSFER_DECODING, 0L);
    if (k.http_version) curl_easy_setopt(h, CURLOPT_HTTP_VERSION, k.http_version);
    if (k.path_as_is) curl_easy_setopt(h, CURLOPT_PATH_AS_IS, 1L);
    if (k.max_filesize > 0) curl_easy_setopt(h, CURLOPT_MAXFILESIZE_LARGE, k.max_filesize);
    if (!k.limit_rate.empty()) {
        double r = atof(k.limit_rate.c_str());
        char unit = (char)tolower(k.limit_rate.back());
        r *= unit == 'k' ? 1024 : unit == 'm' ? 1048576 : unit == 'g' ? 1073741824.0 : 1;
        curl_easy_setopt(h, CURLOPT_MAX_RECV_SPEED_LARGE, (curl_off_t)r);
        curl_easy_setopt(h, CURLOPT_MAX_SEND_SPEED_LARGE, (curl_off_t)r);
    }
    if (!k.proxy.empty()) curl_easy_setopt(h, CURLOPT_PROXY, k.proxy.c_str());
    if (!k.noproxy.empty()) curl_easy_setopt(h, CURLOPT_NOPROXY, k.noproxy.c_str());
    std::string user = k.user;
    if (!user.empty() && user.find(':') == std::string::npos) {
        std::string pw;
        if (Tty* t = c.sh->opt.tty) {
            Tty::LineOpts lo;
            lo.echo = false;
            t->read_line("Enter host password for user '" + user + "':", pw, lo);
            t->write("\n");
        }
        user += ":" + pw;
    }
    if (!user.empty()) {
        curl_easy_setopt(h, CURLOPT_USERPWD, user.c_str());
        curl_easy_setopt(h, CURLOPT_HTTPAUTH, k.auth);
    }
    if (!k.oauth.empty()) {
        curl_easy_setopt(h, CURLOPT_XOAUTH2_BEARER, k.oauth.c_str());
        curl_easy_setopt(h, CURLOPT_HTTPAUTH, (long)CURLAUTH_BEARER);
    }
    std::string referer = k.referer;
    if (ends_with(referer, ";auto")) {
        referer.resize(referer.size() - 5);
        curl_easy_setopt(h, CURLOPT_AUTOREFERER, 1L);
    }
    if (!referer.empty()) curl_easy_setopt(h, CURLOPT_REFERER, referer.c_str());
    std::string cookies = join(k.cookie_data, "; ");
    if (!cookies.empty()) curl_easy_setopt(h, CURLOPT_COOKIE, cookies.c_str());
    for (const auto& f : k.cookie_files) curl_easy_setopt(h, CURLOPT_COOKIEFILE, f == "-" ? "-" : vfs::real(c.path(f)).c_str());
    if (!k.jar.empty()) {
        std::string jp = c.path(k.jar);
        c.before_write(jp);
        curl_easy_setopt(h, CURLOPT_COOKIEJAR, k.jar == "-" ? "-" : vfs::real(jp).c_str());
        if (k.cookie_files.empty()) curl_easy_setopt(h, CURLOPT_COOKIEFILE, "");
    }
    if (k.junk) curl_easy_setopt(h, CURLOPT_COOKIESESSION, 1L);
    if (!k.range.empty()) curl_easy_setopt(h, CURLOPT_RANGE, k.range.c_str());
    if (resume > 0) curl_easy_setopt(h, CURLOPT_RESUME_FROM_LARGE, resume);
    struct curl_slist* resolve = nullptr;
    for (const auto& r : k.resolve) resolve = curl_slist_append(resolve, r.c_str());
    if (resolve) curl_easy_setopt(h, CURLOPT_RESOLVE, resolve);

    struct curl_slist* hdrs = nullptr;
    auto has_header = [&](const char* name) {
        for (const auto& hd : k.headers)
            if (to_lower(hd.substr(0, hd.find_first_of(":;"))) == name) return true;
        return false;
    };
    if (k.json) {
        if (!has_header("content-type")) hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
        if (!has_header("accept")) hdrs = curl_slist_append(hdrs, "Accept: application/json");
    }
    for (const auto& hd : k.headers) hdrs = curl_slist_append(hdrs, hd.c_str());
    if (hdrs) curl_easy_setopt(h, CURLOPT_HTTPHEADER, hdrs);

    curl_mime* mime = nullptr;
    FILE* up = nullptr;
    std::string up_data;
    int rc = 0;
    if (!k.forms.empty()) {
        mime = curl_mime_init(h);
        for (const auto& fs : k.forms) {
            size_t eq = fs.first.find('=');
            if (eq == std::string::npos) {
                live_err(c, "Warning: Illegally formatted input field!\n");
                rc = 26;
                continue;
            }
            curl_mimepart* part = curl_mime_addpart(mime);
            curl_mime_name(part, fs.first.substr(0, eq).c_str());
            std::string v = fs.first.substr(eq + 1);
            if (fs.second || v.empty() || (v[0] != '@' && v[0] != '<')) {
                std::string type;
                if (!fs.second) {   // name=value;type=text/x
                    size_t t = v.find(";type=");
                    if (t != std::string::npos) {
                        type = v.substr(t + 6);
                        v.resize(t);
                    }
                }
                curl_mime_data(part, v.data(), v.size());
                if (!type.empty()) curl_mime_type(part, type.c_str());
                continue;
            }
            // @file[;type=x][;filename=y] uploads a file; <file sends its text as the value.
            bool as_file = v[0] == '@';
            std::vector<std::string> parts = split(v.substr(1), ';', false);
            std::string file = parts.empty() ? "" : parts[0], type, fname;
            for (size_t i = 1; i < parts.size(); i++) {
                if (starts_with(parts[i], "type=")) type = parts[i].substr(5);
                else if (starts_with(parts[i], "filename=")) fname = parts[i].substr(9);
            }
            std::string data;
            if (!c.read_input(file, data)) {
                c.err.clear();
                live_err(c, "curl: (26) Failed to open/read local data from file/application\n");
                rc = 26;
                break;
            }
            curl_mime_data(part, data.data(), data.size());
            if (as_file) {
                curl_mime_filename(part, (fname.empty() ? vfs::basename(file == "-" ? "" : file) : fname).c_str());
                if (type.empty()) {
                    std::string ext = to_lower(vfs::extension(file));
                    type = ext == ".txt" ? "text/plain" : ext == ".html" || ext == ".htm" ? "text/html" : ext == ".json" ? "application/json" :
                           ext == ".png" ? "image/png" : ext == ".jpg" || ext == ".jpeg" ? "image/jpeg" : ext == ".gif" ? "image/gif" :
                           ext == ".pdf" ? "application/pdf" : ext == ".xml" ? "application/xml" : ext == ".css" ? "text/css" :
                           ext == ".js" ? "application/javascript" : ext == ".svg" ? "image/svg+xml" : "application/octet-stream";
                }
            }
            if (!type.empty()) curl_mime_type(part, type.c_str());
        }
        curl_easy_setopt(h, CURLOPT_MIMEPOST, mime);
    } else if (!k.upload.empty()) {
        if (k.upload == "-" || k.upload == ".") {
            up_data = *c.in;
        } else {
            std::string up_path = c.path(k.upload);
            vfs::Stat st = vfs::stat(up_path);
            up = st.exists && !st.is_dir ? fopen(vfs::real(up_path).c_str(), "rb") : nullptr;
            if (!up) {
                if (!k.silent || k.show_error) live_err(c, "curl: Can't open '" + k.upload + "'!\ncurl: try 'curl --help' or 'curl --manual' for more information\n");
                rc = 26;
            } else {
                curl_easy_setopt(h, CURLOPT_INFILESIZE_LARGE, (curl_off_t)st.size);
                if (!url.empty() && url.back() == '/') {
                    url += vfs::basename(k.upload);
                    curl_easy_setopt(h, CURLOPT_URL, url.c_str());
                }
            }
        }
        curl_easy_setopt(h, CURLOPT_UPLOAD, 1L);
        if (up) curl_easy_setopt(h, CURLOPT_READDATA, up);
        else {
            curl_easy_setopt(h, CURLOPT_INFILESIZE_LARGE, (curl_off_t)up_data.size());
            curl_easy_setopt(h, CURLOPT_READFUNCTION, +[](char* buf, size_t sz, size_t n, void* u) -> size_t {
                auto* s = (std::pair<std::string*, size_t>*)u;
                size_t len = std::min(sz * n, s->first->size() - s->second);
                memcpy(buf, s->first->data() + s->second, len);
                s->second += len;
                return len;
            });
        }
    } else if (k.has_data && !k.get) {
        curl_easy_setopt(h, CURLOPT_POSTFIELDS, k.data.c_str());
        curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)k.data.size());
    }
    std::pair<std::string*, size_t> up_state{&up_data, 0};
    if (!k.upload.empty() && !up) curl_easy_setopt(h, CURLOPT_READDATA, &up_state);
    if (k.head) curl_easy_setopt(h, CURLOPT_NOBODY, 1L);
    if (k.get) curl_easy_setopt(h, CURLOPT_HTTPGET, 1L);
    if (!k.method.empty()) curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, k.method.c_str());
    if (k.fail && !k.fail_body) curl_easy_setopt(h, CURLOPT_FAILONERROR, 1L);

    int64_t t0 = now_ms();
    CURLcode code = CURLE_OK;
    for (long attempt = 0; rc == 0; attempt++) {
        errbuf[0] = 0;
        code = curl_easy_perform(h);
        long status = info_long(h, CURLINFO_RESPONSE_CODE);
        bool transient = code == CURLE_OPERATION_TIMEDOUT ||
                         (code == CURLE_OK && (status == 408 || status == 429 || status == 500 || status == 502 || status == 503 || status == 504));
        if (!transient || attempt >= k.retry || !c.alive()) break;
        long wait = k.retry_delay > 0 ? (long)k.retry_delay : std::min(1L << attempt, 600L);
        if (!k.silent) live_err(c, "Warning: Problem : " + std::string(code ? "timeout" : "HTTP error") + ". Will retry in " + std::to_string(wait) +
                                       " seconds. " + std::to_string(k.retry - attempt) + " retr" + (k.retry - attempt == 1 ? "y" : "ies") + " left.\n");
        for (long w = 0; w < wait * 10 && c.alive(); w++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (x.f) {   // the next try starts the file again
            fclose(x.f);
            x.f = nullptr;
            x.opened = false;
            x.written = 0;
        }
    }
    long status = info_long(h, CURLINFO_RESPONSE_CODE);
    if (rc == 0 && code == CURLE_OK && !x.opened && !x.vpath.empty()) x.open();   // an empty body still makes the file
    if (rc == 0) {
        if (x.binary_stop) {
            live_err(c, "Warning: Binary output can mess up your terminal. Use \"--output -\" to tell \nWarning: curl to output it to "
                        "your terminal anyway, or consider \"--output \nWarning: <FILE>\" to save to a file.\n");
            rc = 23;
        } else if (code != CURLE_OK) {
            rc = (int)code;
            if (x.open_failed) snprintf(errbuf, sizeof errbuf, "Failure writing output to destination");
            if (!k.silent || k.show_error) live_err(c, "curl: (" + std::to_string(rc) + ") " + (*errbuf ? errbuf : curl_easy_strerror(code)) + "\n");
        } else if (k.fail_body && status >= 400) {
            rc = 22;
            if (!k.silent || k.show_error) live_err(c, "curl: (22) The requested URL returned error: " + std::to_string(status) + "\n");
        }
    }
    // The meter's last line, for a file: what came, how fast.
    if (!x.vpath.empty() && !k.silent && !k.no_meter && x.opened) {
        curl_off_t dl = info_off(h, CURLINFO_SIZE_DOWNLOAD_T), ul = info_off(h, CURLINFO_SIZE_UPLOAD_T);
        curl_off_t total = info_off(h, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T);
        double t = (now_ms() - t0) / 1000.0;
        if (total < 0) total = dl;
        if (k.bar) {
            live_err(c, std::string(72, '#') + " 100.0%\n");
        } else {
            char line[160];
            snprintf(line, sizeof line, "%3d %s  %3d %s  %3d %s  %s  %s %s %s %s %s\n", total ? (int)(dl * 100 / total) : 100, max5(total).c_str(),
                     total ? (int)(dl * 100 / total) : 100, max5(dl).c_str(), ul ? 100 : 0, max5(ul).c_str(), max5(info_off(h, CURLINFO_SPEED_DOWNLOAD_T)).c_str(),
                     max5(info_off(h, CURLINFO_SPEED_UPLOAD_T)).c_str(), hms(t).c_str(), hms(t).c_str(), "--:--:--",
                     max5(info_off(h, CURLINFO_SPEED_DOWNLOAD_T)).c_str());
            live_err(c, std::string("  % Total    % Received % Xferd  Average Speed   Time    Time     Time  Current\n"
                                    "                                 Dload  Upload   Total   Spent    Left  Speed\n") + line);
        }
    }
    x.close();
    if (!k.write_out.empty()) write_out(c, h, x, k.write_out, url, rc, errbuf);
    if (up) fclose(up);
    if (mime) curl_mime_free(mime);
    curl_slist_free_all(hdrs);
    curl_slist_free_all(resolve);
    curl_easy_cleanup(h);   // writes the cookie jar
    return rc;
}

std::string version_text() {
    curl_version_info_data* v = curl_version_info(CURLVERSION_NOW);
    std::string out = std::string("curl ") + v->version + " (nxsh, OpenCodeNX " + updater::current_version() + ") " + curl_version() + "\nProtocols:";
    out += " file";
    for (const char* const* p = v->protocols; p && *p; p++)
        if (!strcmp(*p, "ftp") || !strcmp(*p, "ftps") || !strcmp(*p, "http") || !strcmp(*p, "https")) out += std::string(" ") + *p;
    out += "\nFeatures:";
    struct {
        int bit;
        const char* name;
    } feats[] = {{CURL_VERSION_ASYNCHDNS, "AsynchDNS"}, {CURL_VERSION_HTTP2, "HTTP2"}, {CURL_VERSION_IPV6, "IPv6"},
                 {CURL_VERSION_LARGEFILE, "Largefile"}, {CURL_VERSION_LIBZ, "libz"}, {CURL_VERSION_SSL, "SSL"}};
    for (auto& f : feats)
        if (v->features & f.bit) out += std::string(" ") + f.name;
    return out + "\n";
}

const char* kHelp =
    "Usage: curl [options...] <url>\n"
    " -d, --data <data>          HTTP POST data (also --data-raw, --data-binary, --data-urlencode, --json)\n"
    " -F, --form <name=content>  Multipart form data (name=@file uploads a file)\n"
    " -G, --get                  Put the -d data in the URL, for a GET\n"
    " -H, --header <header/@file> Pass custom header(s) to server\n"
    " -X, --request <method>     Specify request method to use\n"
    " -o, --output <file>        Write to file instead of stdout (-O: the URL's file name, -J: the server's)\n"
    " -L, --location             Follow redirects\n"
    " -I, --head                 Show document info only (-i: include the headers with the body)\n"
    " -u, --user <user:password> Server user and password (--basic, --digest, --anyauth)\n"
    " -b, --cookie <data|file>   Send cookies from string/file (-c, --cookie-jar <file> writes them)\n"
    " -k, --insecure             Allow insecure server connections\n"
    " -s, --silent               Silent mode (-S: show errors anyway)\n"
    " -f, --fail                 Fail fast with no output on HTTP errors (--fail-with-body)\n"
    " -w, --write-out <format>   Use output FORMAT after completion\n"
    " -A, --user-agent <name>    Send User-Agent <name> to server (-e, --referer <URL>)\n"
    " -m, --max-time <seconds>   Maximum time allowed for transfer (--connect-timeout, --retry <num>)\n"
    " -C, --continue-at <offset> Resumed transfer offset (- for the file's size)\n"
    " -r, --range <range>        Retrieve only the bytes within RANGE\n"
    " -T, --upload-file <file>   Transfer local FILE to destination\n"
    " -D, --dump-header <file>   Write the received headers to <filename>\n"
    " -v, --verbose              Make the operation more talkative\n"
    " -x, --proxy [protocol://]host[:port] Use this proxy\n"
    "     --compressed           Request compressed response\n"
    " -V, --version              Show version number and quit\n";

}  // namespace

int c_curl(Cmd& c) {
    Conf k;
    auto bad = [&](const std::string& msg) {
        live_err(c, "curl: " + msg + "\n" + kTry);
        return 2;
    };
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a.size() > 2 && a[0] == '-' && a[1] == '-') {
            std::string name = a.substr(2);
            bool on = true;
            const Def* d = nullptr;
            for (const auto& e : kDefs)
                if (name == e.lng) d = &e;
            if (!d && starts_with(name, "no-"))
                for (const auto& e : kDefs)
                    if (!e.arg && name.substr(3) == e.lng) {
                        d = &e;
                        on = false;
                    }
            if (!d) return bad("option " + a + ": is unknown");
            std::string v;
            if (d->arg) {
                if (i + 1 >= c.args.size()) return bad("option " + a + ": requires parameter");
                v = c.args[++i];
            }
            apply(c, k, d->id, v, on);
        } else if (a.size() > 1 && a[0] == '-') {
            for (size_t j = 1; j < a.size(); j++) {
                const Def* d = nullptr;
                for (const auto& e : kDefs)
                    if (e.shrt && e.shrt == a[j]) d = &e;
                if (!d) return bad(std::string("option -") + a[j] + ": is unknown");
                std::string v;
                if (d->arg) {
                    if (j + 1 < a.size()) v = a.substr(j + 1);
                    else if (i + 1 < c.args.size()) v = c.args[++i];
                    else return bad(std::string("option -") + a[j] + ": requires parameter");
                    apply(c, k, d->id, v, true);
                    break;
                }
                apply(c, k, d->id, v, true);
            }
        } else {
            k.urls.push_back(a);
        }
    }
    if (k.help) {
        c.out += kHelp;
        return 0;
    }
    if (k.version) {
        c.out += version_text();
        return 0;
    }
    if (k.urls.empty()) {
        live_err(c, std::string("curl: no URL specified!\n") + kTry);
        return 2;
    }
    if (k.head && (k.has_data || !k.forms.empty())) {
        live_err(c, "Warning: You can only select one HTTP request method! You asked for both POST \nWarning: (-d, --data) and HEAD (-I, --head).\n");
        return 2;
    }
    int rc = 0;
    for (size_t i = 0; i < k.urls.size() && c.alive(); i++) {
        std::string out = i < k.outs.size() ? k.outs[i] : k.remote_all ? "\1" : "";
        int r = transfer(c, k, k.urls[i], out);
        if (r) rc = r;
    }
    return rc;
}

}  // namespace oc::nxsh
