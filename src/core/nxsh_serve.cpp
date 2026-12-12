// nxsh_serve.cpp — serve, a static file server that works like Python's
// `python3 -m http.server` (Phase 6.1b): the same options and argparse
// messages, the same answers (files with their MIME type, directory
// listings, the redirect to a folder's slash, index.html, HEAD,
// If-Modified-Since, HTTP/0.9, keep-alive with -p HTTP/1.1, Expect:
// 100-continue), the same error pages and the same log on stderr, as
// Python 3.14 has them. What a console can't do (CGI scripts, HTTPS) says so.
//
// One thread serves every connection with poll(), where Python starts a
// thread for each, and files go out in pieces as the socket takes them.
// Paths are the shell's (the SD card on the console).

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../platform/platform.hpp"
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_tls.hpp"
#include "vfs.hpp"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#ifndef APP_VERSION
#define APP_VERSION "0.0.0-dev"
#endif

namespace oc::nxsh {
namespace {

// mimetypes' own table (Python 3.14), sorted. Python adds the system's
// /etc/mime.types on top; a console has none, so this is the whole table.
struct MimeType {
    const char* ext;
    const char* type;
};
const MimeType kTypes[] = {
    {".3g2", "audio/3gpp2"}, {".3gp", "audio/3gpp"}, {".3gpp", "audio/3gpp"},
    {".3gpp2", "audio/3gpp2"}, {".7z", "application/x-7z-compressed"},
    {".a", "application/octet-stream"}, {".aac", "audio/aac"}, {".adts", "audio/aac"},
    {".ai", "application/postscript"}, {".aif", "audio/x-aiff"}, {".aifc", "audio/x-aiff"},
    {".aiff", "audio/x-aiff"}, {".ass", "audio/aac"}, {".au", "audio/basic"},
    {".avi", "video/vnd.avi"}, {".avif", "image/avif"}, {".bat", "text/plain"},
    {".bcpio", "application/x-bcpio"}, {".bin", "application/octet-stream"}, {".bmp", "image/bmp"},
    {".c", "text/plain"}, {".cdf", "application/x-netcdf"}, {".cpio", "application/x-cpio"},
    {".csh", "application/x-csh"}, {".css", "text/css"}, {".csv", "text/csv"},
    {".deb", "application/x-debian-package"}, {".dll", "application/octet-stream"},
    {".doc", "application/msword"},
    {".docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
    {".dot", "application/msword"}, {".dvi", "application/x-dvi"}, {".emf", "image/emf"},
    {".eml", "message/rfc822"}, {".eot", "application/vnd.ms-fontobject"},
    {".eps", "application/postscript"}, {".epub", "application/epub+zip"}, {".etx", "text/x-setext"},
    {".exe", "application/octet-stream"}, {".fits", "image/fits"}, {".flac", "audio/flac"},
    {".g3", "image/g3fax"}, {".gif", "image/gif"}, {".glb", "model/gltf-binary"},
    {".gltf", "model/gltf+json"}, {".gtar", "application/x-gtar"}, {".gz", "application/gzip"},
    {".h", "text/plain"}, {".h5", "application/x-hdf5"}, {".hdf", "application/x-hdf"},
    {".heic", "image/heic"}, {".heif", "image/heif"}, {".htm", "text/html"}, {".html", "text/html"},
    {".ico", "image/vnd.microsoft.icon"}, {".ief", "image/ief"}, {".jp2", "image/jp2"},
    {".jpe", "image/jpeg"}, {".jpeg", "image/jpeg"}, {".jpg", "image/jpeg"}, {".jpm", "image/jpm"},
    {".jpx", "image/jpx"}, {".js", "text/javascript"}, {".json", "application/json"},
    {".ksh", "text/plain"}, {".latex", "application/x-latex"}, {".loas", "audio/aac"},
    {".m1v", "video/mpeg"}, {".m3u", "application/vnd.apple.mpegurl"},
    {".m3u8", "application/vnd.apple.mpegurl"}, {".m4a", "audio/mp4"}, {".m4v", "video/x-m4v"},
    {".man", "application/x-troff-man"}, {".markdown", "text/markdown"}, {".md", "text/markdown"},
    {".me", "application/x-troff-me"}, {".mht", "message/rfc822"}, {".mhtml", "message/rfc822"},
    {".mif", "application/x-mif"}, {".mjs", "text/javascript"}, {".mk3d", "video/matroska-3d"},
    {".mka", "audio/matroska"}, {".mkv", "video/matroska"}, {".mov", "video/quicktime"},
    {".movie", "video/x-sgi-movie"}, {".mp2", "audio/mpeg"}, {".mp3", "audio/mpeg"},
    {".mp4", "video/mp4"}, {".mpa", "video/mpeg"}, {".mpe", "video/mpeg"}, {".mpeg", "video/mpeg"},
    {".mpg", "video/mpeg"}, {".ms", "application/x-troff-ms"}, {".n3", "text/n3"},
    {".nc", "application/x-netcdf"}, {".nq", "application/n-quads"}, {".nt", "application/n-triples"},
    {".nws", "message/rfc822"}, {".o", "application/octet-stream"},
    {".obj", "application/octet-stream"}, {".oda", "application/oda"},
    {".odg", "application/vnd.oasis.opendocument.graphics"},
    {".odp", "application/vnd.oasis.opendocument.presentation"},
    {".ods", "application/vnd.oasis.opendocument.spreadsheet"},
    {".odt", "application/vnd.oasis.opendocument.text"}, {".ogg", "audio/ogg"}, {".ogv", "video/ogg"},
    {".ogx", "application/ogg"}, {".opus", "audio/opus"}, {".otf", "font/otf"},
    {".p12", "application/x-pkcs12"}, {".p7c", "application/pkcs7-mime"},
    {".pbm", "image/x-portable-bitmap"}, {".pdf", "application/pdf"}, {".pfx", "application/x-pkcs12"},
    {".pgm", "image/x-portable-graymap"}, {".php", "application/x-httpd-php"}, {".pl", "text/plain"},
    {".png", "image/png"}, {".pnm", "image/x-portable-anymap"},
    {".pot", "application/vnd.ms-powerpoint"}, {".ppa", "application/vnd.ms-powerpoint"},
    {".ppm", "image/x-portable-pixmap"}, {".pps", "application/vnd.ms-powerpoint"},
    {".ppt", "application/vnd.ms-powerpoint"},
    {".pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation"},
    {".ps", "application/postscript"}, {".pwz", "application/vnd.ms-powerpoint"},
    {".py", "text/x-python"}, {".pyc", "application/x-python-code"},
    {".pyo", "application/x-python-code"}, {".qt", "video/quicktime"}, {".ra", "audio/x-pn-realaudio"},
    {".ram", "application/x-pn-realaudio"}, {".rar", "application/vnd.rar"},
    {".ras", "image/x-cmu-raster"}, {".rdf", "application/xml"}, {".rgb", "image/x-rgb"},
    {".roff", "application/x-troff"}, {".rpm", "application/x-rpm"}, {".rst", "text/x-rst"},
    {".rtf", "text/rtf"}, {".rtx", "text/richtext"}, {".sgm", "text/x-sgml"}, {".sgml", "text/x-sgml"},
    {".sh", "application/x-sh"}, {".shar", "application/x-shar"}, {".snd", "audio/basic"},
    {".so", "application/octet-stream"}, {".src", "application/x-wais-source"}, {".srt", "text/plain"},
    {".stl", "model/stl"}, {".sv4cpio", "application/x-sv4cpio"}, {".sv4crc", "application/x-sv4crc"},
    {".svg", "image/svg+xml"}, {".swf", "application/x-shockwave-flash"},
    {".t", "application/x-troff"}, {".t38", "image/t38"}, {".tar", "application/x-tar"},
    {".tcl", "application/x-tcl"}, {".tex", "application/x-tex"}, {".texi", "application/x-texinfo"},
    {".texinfo", "application/x-texinfo"}, {".tfx", "image/tiff-fx"}, {".tif", "image/tiff"},
    {".tiff", "image/tiff"}, {".tr", "application/x-troff"}, {".trig", "application/trig"},
    {".tsv", "text/tab-separated-values"}, {".ttf", "font/ttf"}, {".txt", "text/plain"},
    {".ustar", "application/x-ustar"}, {".vcf", "text/x-vcard"}, {".vtt", "text/vtt"},
    {".wasm", "application/wasm"}, {".wav", "audio/vnd.wave"}, {".weba", "audio/webm"},
    {".webm", "video/webm"}, {".webmanifest", "application/manifest+json"}, {".webp", "image/webp"},
    {".wiz", "application/msword"}, {".wmf", "image/wmf"}, {".wmv", "video/x-ms-wmv"},
    {".woff", "font/woff"}, {".woff2", "font/woff2"}, {".wsdl", "application/xml"},
    {".xbm", "image/x-xbitmap"}, {".xlb", "application/vnd.ms-excel"},
    {".xls", "application/vnd.ms-excel"},
    {".xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet"},
    {".xml", "text/xml"}, {".xpdl", "application/xml"}, {".xpm", "image/x-xpixmap"},
    {".xsl", "application/xml"}, {".xwd", "image/x-xwindowdump"}, {".yaml", "application/yaml"},
    {".yml", "application/yaml"}, {".zip", "application/zip"},
};

const char* lookup_type(const std::string& ext) {
    auto it = std::lower_bound(std::begin(kTypes), std::end(kTypes), ext,
                               [](const MimeType& m, const std::string& e) { return strcmp(m.ext, e.c_str()) < 0; });
    if (it != std::end(kTypes) && ext == it->ext) return it->type;
    return nullptr;
}

constexpr size_t kMaxLine = 65536;     // http.client's _MAXLINE
constexpr size_t kMaxHeaders = 100;    // and _MAXHEADERS
constexpr size_t kMaxIn = 7u << 20;    // read no further ahead than a request can be
constexpr size_t kOutHigh = 1u << 20;  // answer the next request once the last one is this far out
constexpr size_t kMaxConns = 16;

const char* const kUsage =
    "usage: serve [-h] [--cgi] [-b ADDRESS] [-d DIRECTORY] [-p VERSION]\n"
    "             [--tls-cert PATH] [--tls-key PATH] [--tls-password-file PATH]\n"
    "             [port]\n";

const char* const kHelp =
    "\n"
    "positional arguments:\n"
    "  port                  bind to this port (default: 8000)\n"
    "\n"
    "options:\n"
    "  -h, --help            show this help message and exit\n"
    "  --cgi                 run as CGI server\n"
    "  -b, --bind ADDRESS    bind to this address (default: all interfaces)\n"
    "  -d, --directory DIRECTORY\n"
    "                        serve this directory (default: current directory)\n"
    "  -p, --protocol VERSION\n"
    "                        conform to this HTTP version (default: HTTP/1.0)\n"
    "  --tls-cert PATH       path to the TLS certificate chain file\n"
    "  --tls-key PATH        path to the TLS key file\n"
    "  --tls-password-file PATH\n"
    "                        path to the password file for the TLS key\n";

// http.server's DEFAULT_ERROR_MESSAGE.
const char* const kErrorPage =
    "<!DOCTYPE HTML>\n"
    "<html lang=\"en\">\n"
    "    <head>\n"
    "        <meta charset=\"utf-8\">\n"
    "        <style type=\"text/css\">\n"
    "            :root {\n"
    "                color-scheme: light dark;\n"
    "            }\n"
    "        </style>\n"
    "        <title>Error response</title>\n"
    "    </head>\n"
    "    <body>\n"
    "        <h1>Error response</h1>\n"
    "        <p>Error code: %d</p>\n"
    "        <p>Message: %s.</p>\n"
    "        <p>Error code explanation: %d - %s.</p>\n"
    "    </body>\n"
    "</html>\n";

// HTTPStatus: phrase and description of the codes a file server sends.
std::pair<const char*, const char*> status_text(int code) {
    switch (code) {
    case 100: return {"Continue", "Request received, please continue"};
    case 200: return {"OK", "Request fulfilled, document follows"};
    case 301: return {"Moved Permanently", "Object moved permanently -- see URI list"};
    case 304: return {"Not Modified", "Document has not changed since given time"};
    case 400: return {"Bad Request", "Bad request syntax or unsupported method"};
    case 404: return {"Not Found", "Nothing matches the given URI"};
    case 414: return {"URI Too Long", "URI is too long"};
    case 431:
        return {"Request Header Fields Too Large",
                "The server is unwilling to process the request because its header fields are too large"};
    case 501: return {"Not Implemented", "Server does not support this operation"};
    case 505: return {"HTTP Version Not Supported", "Cannot fulfill request"};
    }
    return {"???", "???"};
}

// ── Python's str, for text that came off the wire as Latin-1 ──

std::string ascii_lower(std::string s) {
    for (auto& ch : s)
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
    return s;
}
std::string ascii_upper(std::string s) {
    for (auto& ch : s)
        if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
    return s;
}
bool is_digit(char ch) { return ch >= '0' && ch <= '9'; }

// str.isspace() of a Latin-1 character.
bool py_space(unsigned char ch) { return (ch >= 9 && ch <= 13) || (ch >= 0x1c && ch <= 0x20) || ch == 0x85 || ch == 0xa0; }

std::vector<std::string> py_split(const std::string& s) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && py_space((unsigned char)s[i])) i++;
        size_t j = i;
        while (j < s.size() && !py_space((unsigned char)s[j])) j++;
        if (j > i) out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}
std::vector<std::string> split_on(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        size_t p = s.find(sep, start);
        out.push_back(s.substr(start, p == std::string::npos ? std::string::npos : p - start));
        if (p == std::string::npos) return out;
        start = p + 1;
    }
}
bool ends_with(const std::string& s, const char* t) {
    size_t n = strlen(t);
    return s.size() >= n && s.compare(s.size() - n, n, t) == 0;
}

// int() of a str: spaces around, a sign, digits with single underscores
// between them. Too big for a long long saturates (every caller then fails).
bool py_int(const std::string& s0, long long& v) {
    size_t a = 0, b = s0.size();
    while (a < b && py_space((unsigned char)s0[a])) a++;
    while (b > a && py_space((unsigned char)s0[b - 1])) b--;
    size_t i = a;
    bool neg = false;
    if (i < b && (s0[i] == '+' || s0[i] == '-')) neg = s0[i++] == '-';
    if (i >= b) return false;
    long long r = 0;
    bool prev_digit = false;
    for (; i < b; i++) {
        char ch = s0[i];
        if (ch == '_') {
            if (!prev_digit || i + 1 >= b || !is_digit(s0[i + 1])) return false;
            prev_digit = false;
            continue;
        }
        if (!is_digit(ch)) return false;
        r = r > (LLONG_MAX - 9) / 10 ? LLONG_MAX : r * 10 + (ch - '0');
        prev_digit = true;
    }
    v = neg ? -r : r;
    return true;
}

// Latin-1 text (a byte per character) as UTF-8.
std::string utf8(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (unsigned char ch : s) {
        if (ch < 0x80) {
            o += (char)ch;
        } else {
            o += (char)(0xc0 | (ch >> 6));
            o += (char)(0x80 | (ch & 0x3f));
        }
    }
    return o;
}

// repr() of a str of Latin-1 characters (the result is Latin-1 too).
std::string py_repr(const std::string& s) {
    char q = (s.find('\'') != std::string::npos && s.find('"') == std::string::npos) ? '"' : '\'';
    std::string o(1, q);
    for (unsigned char ch : s) {
        if (ch == (unsigned char)q || ch == '\\') {
            o += '\\';
            o += (char)ch;
        } else if (ch == '\t') {
            o += "\\t";
        } else if (ch == '\n') {
            o += "\\n";
        } else if (ch == '\r') {
            o += "\\r";
        } else if (ch < 0x20 || (ch >= 0x7f && ch <= 0xa0) || ch == 0xad) {
            char b[8];
            snprintf(b, sizeof b, "\\x%02x", ch);
            o += b;
        } else {
            o += (char)ch;
        }
    }
    o += q;
    return o;
}

// log_message's escapes: control characters as \xNN, the backslash doubled.
std::string log_escape(const std::string& s) {
    std::string o;
    for (unsigned char ch : s) {
        if (ch < 0x20 || (ch >= 0x7f && ch <= 0x9f)) {
            char b[8];
            snprintf(b, sizeof b, "\\x%02x", ch);
            o += b;
        } else if (ch == '\\') {
            o += "\\\\";
        } else {
            o += (char)ch;
        }
    }
    return o;
}

// html.escape(s, quote=False).
std::string html_escape(const std::string& s) {
    std::string o;
    for (char ch : s) {
        if (ch == '&') o += "&amp;";
        else if (ch == '<') o += "&lt;";
        else if (ch == '>') o += "&gt;";
        else o += ch;
    }
    return o;
}

// bytes.decode('utf-8', 'replace'): a U+FFFD for each invalid piece.
std::string utf8_replace(const std::string& b) {
    static const char kRepl[] = "\xEF\xBF\xBD";
    std::string o;
    size_t i = 0, n = b.size();
    while (i < n) {
        unsigned char c0 = (unsigned char)b[i];
        if (c0 < 0x80) {
            o += (char)c0;
            i++;
            continue;
        }
        int need;
        unsigned char lo = 0x80, hi = 0xbf;
        if (c0 >= 0xc2 && c0 <= 0xdf) {
            need = 1;
        } else if (c0 >= 0xe0 && c0 <= 0xef) {
            need = 2;
            if (c0 == 0xe0) lo = 0xa0;
            else if (c0 == 0xed) hi = 0x9f;
        } else if (c0 >= 0xf0 && c0 <= 0xf4) {
            need = 3;
            if (c0 == 0xf0) lo = 0x90;
            else if (c0 == 0xf4) hi = 0x8f;
        } else {
            o += kRepl;
            i++;
            continue;
        }
        size_t j = i + 1;
        int got = 0;
        while (got < need && j < n) {
            unsigned char cc = (unsigned char)b[j];
            if (cc < (got == 0 ? lo : 0x80) || cc > (got == 0 ? hi : 0xbf)) break;
            j++;
            got++;
        }
        if (got == need) o.append(b, i, j - i);
        else o += kRepl;
        i = j;
    }
    return o;
}

int hexval(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

// urllib.parse.unquote() of a Latin-1 str, as UTF-8: %XX in runs of ASCII
// become bytes read as UTF-8; other characters stay what they are.
std::string unquote(const std::string& s) {
    if (s.find('%') == std::string::npos) return utf8(s);
    std::string o;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = i;
        if ((unsigned char)s[i] >= 0x80) {
            while (j < s.size() && (unsigned char)s[j] >= 0x80) j++;
            o += utf8(s.substr(i, j - i));
        } else {
            while (j < s.size() && (unsigned char)s[j] < 0x80) j++;
            std::string bytes;
            for (size_t k = i; k < j; k++) {
                int h1 = k + 2 < j ? hexval(s[k + 1]) : -1, h2 = k + 2 < j ? hexval(s[k + 2]) : -1;
                if (s[k] == '%' && h1 >= 0 && h2 >= 0) {
                    bytes += (char)(h1 * 16 + h2);
                    k += 2;
                } else {
                    bytes += s[k];
                }
            }
            o += utf8_replace(bytes);
        }
        i = j;
    }
    return o;
}

// urllib.parse.quote(s) of UTF-8 text, '/' kept.
std::string quote(const std::string& s) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string o;
    for (unsigned char ch : s) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' ||
            ch == '-' || ch == '~' || ch == '/') {
            o += (char)ch;
        } else {
            o += '%';
            o += kHex[ch >> 4];
            o += kHex[ch & 15];
        }
    }
    return o;
}

// posixpath.splitext.
std::pair<std::string, std::string> splitext(const std::string& p) {
    size_t sep = p.rfind('/');
    size_t start = sep == std::string::npos ? 0 : sep + 1;
    size_t dot = p.rfind('.');
    if (dot != std::string::npos && dot >= start)
        for (size_t k = start; k < dot; k++)
            if (p[k] != '.') return {p.substr(0, dot), p.substr(dot)};
    return {p, ""};
}

// SimpleHTTPRequestHandler.guess_type, with mimetypes' guess_file_type.
std::string guess_type(const std::string& path) {
    static const std::pair<const char*, const char*> kOwn[] = {
        {".gz", "application/gzip"}, {".Z", "application/octet-stream"},
        {".bz2", "application/x-bzip2"}, {".xz", "application/x-xz"}};
    auto own = [](const std::string& e) -> const char* {
        for (auto& o : kOwn)
            if (e == o.first) return o.second;
        return nullptr;
    };
    std::string ext = splitext(path).second;
    if (const char* t = own(ext)) return t;
    if (const char* t = own(ascii_lower(ext))) return t;
    static const std::pair<const char*, const char*> kSuffix[] = {
        {".svgz", ".svg.gz"}, {".tgz", ".tar.gz"}, {".taz", ".tar.gz"},
        {".tz", ".tar.gz"},   {".tbz2", ".tar.bz2"}, {".txz", ".tar.xz"}};
    static const char* const kEncodings[] = {".gz", ".Z", ".bz2", ".xz", ".br"};
    auto parts = splitext(path);
    for (bool again = true; again;) {
        again = false;
        std::string el = ascii_lower(parts.second);
        for (auto& s : kSuffix)
            if (el == s.first) {
                parts = splitext(parts.first + s.second);
                again = true;
                break;
            }
    }
    for (const char* e : kEncodings)
        if (parts.second == e) {
            parts = splitext(parts.first);
            break;
        }
    if (const char* t = lookup_type(ascii_lower(parts.second))) return t;
    return "application/octet-stream";
}

// posixpath.normpath, then the words translate_path keeps.
std::vector<std::string> path_words(const std::string& path) {
    bool absolute = !path.empty() && path[0] == '/';
    std::vector<std::string> comps;
    for (const std::string& comp : split_on(path, '/')) {
        if (comp.empty() || comp == ".") continue;
        if (comp != ".." || (!absolute && comps.empty()) || (!comps.empty() && comps.back() == "..")) comps.push_back(comp);
        else if (!comps.empty()) comps.pop_back();
    }
    std::vector<std::string> words;
    for (auto& w : comps)
        if (w != "." && w != "..") words.push_back(w);
    return words;
}

// email.utils' _parsedate_tz: the date, and its zone offset in seconds
// (none when the date has no zone, or says -0000).
struct PDate {
    long long y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
    bool has_tz = false;
    long long tz = 0;
};
bool parsedate_tz(const std::string& text, PDate& r) {
    static const char* const kMonths[] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug",
                                          "sep", "oct", "nov", "dec", "january", "february", "march", "april",
                                          "may", "june", "july", "august", "september", "october", "november", "december"};
    static const char* const kDays[] = {"mon", "tue", "wed", "thu", "fri", "sat", "sun"};
    auto month = [](const std::string& m) -> int {
        for (int i = 0; i < 24; i++)
            if (m == kMonths[i]) return i;
        return -1;
    };
    std::vector<std::string> data = py_split(text);
    if (data.empty()) return false;
    bool dayname = ends_with(data[0], ",");
    for (const char* d : kDays)
        if (ascii_lower(data[0]) == d) dayname = true;
    if (dayname) {
        data.erase(data.begin());
    } else {
        size_t i = data[0].rfind(',');
        if (i != std::string::npos) data[0] = data[0].substr(i + 1);
    }
    if (data.size() == 3) {
        auto stuff = split_on(data[0], '-');
        if (stuff.size() == 3) {
            stuff.insert(stuff.end(), data.begin() + 1, data.end());
            data = stuff;
        }
    }
    if (data.size() == 4) {
        std::string s = data[3];
        size_t i = s.find('+');
        if (i == std::string::npos) i = s.find('-');
        if (i != std::string::npos && i > 0) {
            data[3] = s.substr(0, i);
            data.push_back(s.substr(i));
        } else {
            data.push_back("");
        }
    }
    if (data.size() < 5) return false;
    std::string dd = data[0], mm = data[1], yy = data[2], tm = data[3], tz = data[4];
    if (dd.empty() || mm.empty() || yy.empty()) return false;
    mm = ascii_lower(mm);
    int mi = month(mm);
    if (mi < 0) {
        std::string t = mm;
        mm = ascii_lower(dd);
        dd = t;
        mi = month(mm);
        if (mi < 0) return false;
    }
    long long mon = mi + 1;
    if (mon > 12) mon -= 12;
    if (dd.back() == ',') dd.pop_back();
    size_t colon = yy.find(':');
    if (colon != std::string::npos && colon > 0) std::swap(yy, tm);
    if (yy.empty()) return false;
    if (yy.back() == ',') {
        yy.pop_back();
        if (yy.empty()) return false;
    }
    if (!is_digit(yy[0])) std::swap(yy, tz);
    if (tm.empty()) return false;
    if (tm.back() == ',') tm.pop_back();
    std::vector<std::string> t = split_on(tm, ':');
    std::string thh, tmm, tss = "0";
    if (t.size() == 2) {
        thh = t[0], tmm = t[1];
    } else if (t.size() == 3) {
        thh = t[0], tmm = t[1], tss = t[2];
    } else if (t.size() == 1 && tm.find('.') != std::string::npos) {
        t = split_on(tm, '.');
        if (t.size() == 2) thh = t[0], tmm = t[1];
        else if (t.size() == 3) thh = t[0], tmm = t[1], tss = t[2];
        else return false;
    } else {
        return false;
    }
    if (!py_int(yy, r.y) || !py_int(dd, r.d) || !py_int(thh, r.h) || !py_int(tmm, r.mi) || !py_int(tss, r.s)) return false;
    r.mo = mon;
    if (r.y < 100) r.y += r.y > 68 ? 1900 : 2000;
    tz = ascii_upper(tz);
    static const std::pair<const char*, int> kZones[] = {
        {"UT", 0},     {"UTC", 0},    {"GMT", 0},    {"Z", 0},      {"AST", -400}, {"ADT", -300}, {"EST", -500},
        {"EDT", -400}, {"CST", -600}, {"CDT", -500}, {"MST", -700}, {"MDT", -600}, {"PST", -800}, {"PDT", -700}};
    r.has_tz = false;
    for (auto& z : kZones)
        if (tz == z.first) r.has_tz = true, r.tz = z.second;
    if (!r.has_tz) {
        long long v;
        if (py_int(tz, v)) {
            r.has_tz = true;
            r.tz = v;
            if (v == 0 && !tz.empty() && tz[0] == '-') r.has_tz = false;
        }
    }
    if (r.has_tz && r.tz) {
        long long sign = r.tz < 0 ? -1 : 1, off = r.tz < 0 ? -r.tz : r.tz;
        r.tz = sign * ((off / 100) * 3600 + (off % 100) * 60);
    }
    return true;
}

// The date is one datetime() takes.
bool valid_date(const PDate& p) {
    static const int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (p.y < 1 || p.y > 9999 || p.mo < 1 || p.mo > 12) return false;
    bool leap = (p.y % 4 == 0 && p.y % 100 != 0) || p.y % 400 == 0;
    int dim = kDays[p.mo - 1] + (p.mo == 2 && leap ? 1 : 0);
    return p.d >= 1 && p.d <= dim && p.h >= 0 && p.h <= 23 && p.mi >= 0 && p.mi <= 59 && p.s >= 0 && p.s <= 59;
}

const char* const kWeekdays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
const char* const kMonthNames[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

// email.utils.formatdate(t, usegmt=True).
std::string http_date(int64_t t) {
    struct tm g;
    int off = 0;
    broken_down(t, true, g, off);
    char b[64];
    snprintf(b, sizeof b, "%s, %02d %s %04d %02d:%02d:%02d GMT", kWeekdays[g.tm_wday % 7], g.tm_mday,
             kMonthNames[g.tm_mon % 12], g.tm_year + 1900, g.tm_hour, g.tm_min, g.tm_sec);
    return b;
}

std::string numeric_host(const struct sockaddr* sa, socklen_t len) {
    char host[NI_MAXHOST];
    if (getnameinfo(sa, len, host, sizeof host, nullptr, 0, NI_NUMERICHOST) != 0) return "?";
    return host;
}

// str(OSError) for a file Python could not open: "[Errno 2] No such file or
// directory: 'name'".
std::string os_error(const std::string& name, const std::string& why) {
    static const struct {
        const char* text;
        int no;
    } kErrnos[] = {{"No such file or directory", 2}, {"Permission denied", 13}, {"Is a directory", 21},
                   {"Not a directory", 20}, {"Input/output error", 5}};
    for (auto& e : kErrnos)
        if (why == e.text) return "[Errno " + std::to_string(e.no) + "] " + why + ": " + py_repr(name);
    return why + ": " + py_repr(name);
}

// str.strip(): the whitespace at both ends.
std::string py_strip(const std::string& s) {
    auto ws = [](unsigned char ch) { return ch == ' ' || (ch >= 0x09 && ch <= 0x0d) || (ch >= 0x1c && ch <= 0x1f); };
    size_t b = 0, e = s.size();
    while (b < e && ws((unsigned char)s[b])) b++;
    while (e > b && ws((unsigned char)s[e - 1])) e--;
    return s.substr(b, e - b);
}

void set_nonblock(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl != -1) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

class Serve {
public:
    explicit Serve(Cmd& c) : c_(c), rbuf_(65536) {}
    ~Serve() {
        for (auto& k : conns_) drop(*k);
        if (lfd_ >= 0) close(lfd_);
    }
    int main(const std::vector<std::string>& args);

private:
    struct Conn {
        int fd = -1;
        std::string addr;       // the client, as the log shows it
        std::string in;         // received, not yet read as a request
        bool eof = false;       // the client is done sending
        std::string out;        // to send
        size_t sent = 0;
        FILE* file = nullptr;   // the rest of a file being sent
        bool close_after = false;
        bool dead = false;
        std::unique_ptr<tls::ServerConn> tls;   // HTTPS: the connection's TLS
    };
    // One request, as BaseHTTPRequestHandler keeps it.
    struct Req {
        std::string requestline, command, path, version;
        bool has_command = false;
        bool close = true;
        std::vector<std::pair<std::string, std::string>> headers;
        const std::string* header(const char* name) const {
            std::string want = ascii_lower(name);
            for (auto& h : headers)
                if (ascii_lower(h.first) == want) return &h.second;
            return nullptr;
        }
    };
    enum Step { kNeedMore, kDone };

    Cmd& c_;
    std::vector<char> rbuf_;
    int lfd_ = -1;
    std::vector<std::unique_ptr<Conn>> conns_;
    // Options.
    bool cgi_ = false;
    bool has_bind_ = false, has_cert_ = false, has_key_ = false, has_pw_ = false;
    std::string bind_, dir_ = ".", protocol_ = "HTTP/1.0";
    std::string cert_, key_, pwfile_, password_;
    std::shared_ptr<tls::ServerContext> tls_;
    long long port_ = 8000;

    int parse(const std::vector<std::string>& args);
    int arg_error(const std::string& m) {
        live_err(c_, std::string(kUsage) + "serve: error: " + m + "\n");
        return 2;
    }
    int listen_on();
    int load_tls();
    void accept_all();
    void read_some(Conn& k);
    void write_some(Conn& k);
    void service(Conn& k);
    void drop(Conn& k) {
        if (k.file) fclose(k.file);
        k.file = nullptr;
        if (k.tls) k.tls->close_notify();
        k.tls.reset();
        if (k.fd >= 0) {
            shutdown(k.fd, SHUT_WR);
            close(k.fd);
        }
        k.fd = -1;
        k.dead = true;
    }

    Step handle_one(Conn& k);
    void log(const Conn& k, const std::string& msg);
    void send_response_only(Conn& k, Req& r, int code, const std::string& message);
    void send_response(Conn& k, Req& r, int code, const std::string& message = std::string());
    void send_header(Conn& k, Req& r, const std::string& key, const std::string& value);
    void end_headers(Conn& k, Req& r);
    void send_error(Conn& k, Req& r, int code, const std::string& message = std::string(),
                    const std::string& explain = std::string());
    void send_head(Conn& k, Req& r);
    void list_directory(Conn& k, Req& r, const std::string& vpath);
    std::string translate_path(const std::string& path) const;
};

// ── Options, as argparse reads them ──

int Serve::parse(const std::vector<std::string>& args) {
    struct Opt {
        const char* sh;
        const char* lg;
        bool takes;
    };
    static const Opt kOpts[] = {
        {"-h", "--help", false},     {nullptr, "--cgi", false},       {"-b", "--bind", true},
        {"-d", "--directory", true}, {"-p", "--protocol", true},      {nullptr, "--tls-cert", true},
        {nullptr, "--tls-key", true}, {nullptr, "--tls-password-file", true},
    };
    auto name_of = [](const Opt& o) {
        return std::string("argument ") + (o.sh ? std::string(o.sh) + "/" : std::string()) + o.lg;
    };
    auto negative_number = [](const std::string& a) {
        if (a.size() < 2 || a[0] != '-') return false;
        size_t i = 1, digits = 0;
        while (i < a.size() && is_digit(a[i])) i++, digits++;
        if (i == a.size()) return digits > 0;
        if (a[i] != '.') return false;
        i++;
        size_t frac = 0;
        while (i < a.size() && is_digit(a[i])) i++, frac++;
        return i == a.size() && frac > 0;
    };
    // An argument argparse reads as an option ('O'), not a value ('A').
    auto is_option = [&](const std::string& a) {
        if (a.size() < 2 || a[0] != '-') return false;
        for (auto& o : kOpts)
            if ((o.sh && a == o.sh) || a == o.lg) return true;
        if (negative_number(a)) return false;
        if (a.find(' ') != std::string::npos) {
            // Only an option that matches (exactly or as a prefix) still counts.
            std::string head = a.substr(0, a.find('='));
            for (auto& o : kOpts)
                if (std::string(o.lg).rfind(head, 0) == 0 || (o.sh && a.compare(0, 2, o.sh) == 0)) return true;
            return false;
        }
        return true;
    };
    auto set = [&](const Opt& o, const std::string& v) {
        std::string lg = o.lg;
        if (lg == "--bind") bind_ = v, has_bind_ = true;
        else if (lg == "--directory") dir_ = v;
        else if (lg == "--protocol") protocol_ = v;
        else if (lg == "--tls-cert") cert_ = v, has_cert_ = !v.empty();   // "" is no file, as `if args.tls_cert:` reads it
        else if (lg == "--tls-key") key_ = v, has_key_ = !v.empty();
        else if (lg == "--tls-password-file") pwfile_ = v, has_pw_ = !v.empty();
    };
    std::vector<std::string> extras;
    bool dashdash = false, have_port = false;
    for (size_t i = 1; i < args.size(); i++) {
        const std::string& a = args[i];
        if (!dashdash && a == "--") {
            dashdash = true;
            continue;
        }
        if (dashdash || !is_option(a)) {
            if (have_port) {
                extras.push_back(a);
                continue;
            }
            long long v;
            if (!py_int(a, v)) return arg_error("argument port: invalid int value: " + py_repr(a));
            port_ = v;
            have_port = true;
            continue;
        }
        // Which option: exact, NAME=VALUE, -xVALUE, or a unique prefix.
        const Opt* opt = nullptr;
        std::string explicit_arg;
        bool has_explicit = false, single = false;
        for (auto& o : kOpts)
            if ((o.sh && a == o.sh) || a == o.lg) opt = &o, single = o.sh && a == o.sh;
        if (!opt) {
            size_t eq = a.find('=');
            if (eq != std::string::npos) {
                std::string head = a.substr(0, eq);
                for (auto& o : kOpts)
                    if ((o.sh && head == o.sh) || head == o.lg) {
                        opt = &o;
                        single = o.sh && head == o.sh;
                        explicit_arg = a.substr(eq + 1);
                        has_explicit = true;
                    }
            }
        }
        if (!opt) {
            std::vector<const Opt*> matches;
            std::vector<std::string> names;
            if (a.compare(0, 2, "--") == 0) {
                size_t eq = a.find('=');
                std::string prefix = a.substr(0, eq);
                for (auto& o : kOpts)
                    if (std::string(o.lg).rfind(prefix, 0) == 0) matches.push_back(&o), names.push_back(o.lg);
                if (matches.size() == 1 && eq != std::string::npos) explicit_arg = a.substr(eq + 1), has_explicit = true;
            } else {
                std::string two = a.substr(0, 2);
                for (auto& o : kOpts) {
                    if (o.sh && two == o.sh) {
                        matches.push_back(&o);
                        names.push_back(o.sh);
                        explicit_arg = a.substr(2);
                        has_explicit = true;
                        single = true;
                    } else if (std::string(o.lg).rfind(a, 0) == 0) {
                        matches.push_back(&o);
                        names.push_back(o.lg);
                    }
                }
            }
            if (matches.size() > 1) {
                std::string all;
                for (auto& n : names) all += (all.empty() ? "" : ", ") + n;
                return arg_error("ambiguous option: " + a + " could match " + all);
            }
            if (matches.empty()) {
                extras.push_back(a);
                continue;
            }
            opt = matches[0];
        }
        // A cluster of short flags: -h, then what follows it.
        bool help = false;
        while (!opt->takes && has_explicit) {
            if (!single || explicit_arg.empty())
                return arg_error(name_of(*opt) + ": ignored explicit argument " + py_repr(explicit_arg));
            if (std::string(opt->lg) == "--help") help = true;
            else cgi_ = true;
            std::string next = std::string("-") + explicit_arg[0];
            const Opt* n = nullptr;
            for (auto& o : kOpts)
                if (o.sh && next == o.sh) n = &o;
            if (!n) return arg_error(name_of(*opt) + ": ignored explicit argument " + py_repr(explicit_arg));
            opt = n;
            explicit_arg = explicit_arg.substr(1);
            if (opt->takes) break;
            has_explicit = !explicit_arg.empty();
        }
        if (!opt->takes) {
            if (std::string(opt->lg) == "--help") help = true;
            else cgi_ = true;
        } else if (has_explicit) {
            set(*opt, explicit_arg);
        } else if (i + 1 < args.size() && !(args[i + 1] == "--") && !is_option(args[i + 1])) {
            set(*opt, args[++i]);
        } else {
            return arg_error(name_of(*opt) + ": expected one argument");
        }
        if (help) {
            live_out(c_) += std::string(kUsage) + kHelp;
            live_out(c_);
            return 0;
        }
    }
    if (!extras.empty()) {
        std::string all;
        for (auto& e : extras) all += (all.empty() ? "" : " ") + e;
        return arg_error("unrecognized arguments: " + all);
    }
    if (!has_cert_ && has_key_) return arg_error("--tls-key requires --tls-cert to be set");
    if (has_pw_ && !has_cert_) return arg_error("--tls-password-file requires --tls-cert to be set");
    if (has_pw_) {
        std::string why;
        std::string path = c_.path(pwfile_);
        if (vfs::is_dir(path)) why = "Is a directory";
        if (!why.empty() || !vfs::read_file(path, password_, 1u << 20, &why))
            return arg_error("Failed to read TLS password file: " + os_error(pwfile_, why));
        password_ = py_strip(password_);
    }
    return -1;
}

// ── The socket ──

int Serve::listen_on() {
    if (port_ < 0 || port_ > 65535) {
        live_err(c_, "serve: port must be 0-65535.\n");
        return 1;
    }
    struct addrinfo hints;
    memset(&hints, 0, sizeof hints);
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    struct addrinfo* res = nullptr;
    std::string ps = std::to_string(port_);
    struct sockaddr_storage ss;
    socklen_t sslen = 0;
    memset(&ss, 0, sizeof ss);
    int family = AF_INET;
#ifdef __SWITCH__
    if (!has_bind_) {
        auto* sin = (struct sockaddr_in*)&ss;
        sin->sin_family = AF_INET;
        sin->sin_port = htons((uint16_t)port_);
        sin->sin_addr.s_addr = htonl(INADDR_ANY);
        sslen = sizeof *sin;
    } else
#endif
    {
        int e = getaddrinfo(has_bind_ ? bind_.c_str() : nullptr, ps.c_str(), &hints, &res);
        if (e != 0 || !res) {
            live_err(c_, "serve: " + (has_bind_ ? bind_ : std::string("*")) + ": " + gai_strerror(e) + "\n");
            return 1;
        }
        family = res->ai_family;
        memcpy(&ss, res->ai_addr, std::min((size_t)res->ai_addrlen, sizeof ss));
        sslen = (socklen_t)res->ai_addrlen;
        freeaddrinfo(res);
    }
    if (((struct sockaddr*)&ss)->sa_family) family = ((struct sockaddr*)&ss)->sa_family;
    lfd_ = socket(family, SOCK_STREAM, 0);
    if (lfd_ < 0) {
        live_err(c_, std::string("serve: socket: ") + strerror(errno) + "\n");
        return 1;
    }
    int one = 1, zero = 0;
    setsockopt(lfd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#ifdef IPV6_V6ONLY
    if (family == AF_INET6) setsockopt(lfd_, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof zero);
#else
    (void)zero;
#endif
    if (bind(lfd_, (struct sockaddr*)&ss, sslen) != 0 || listen(lfd_, 5) != 0) {
        live_err(c_, "serve: cannot listen on port " + ps + ": " + strerror(errno) + "\n");
        return 1;
    }
    set_nonblock(lfd_);
    if (has_cert_) {   // after the socket, as HTTPSServer.server_activate() makes its context
        int rc = load_tls();
        if (rc >= 0) return rc;
    }
    struct sockaddr_storage me;
    socklen_t melen = sizeof me;
    std::string host = "0.0.0.0";
    long long port = port_;
    if (getsockname(lfd_, (struct sockaddr*)&me, &melen) == 0) {
        host = numeric_host((struct sockaddr*)&me, melen);
        if (me.ss_family == AF_INET) port = ntohs(((struct sockaddr_in*)&me)->sin_port);
        else if (me.ss_family == AF_INET6) port = ntohs(((struct sockaddr_in6*)&me)->sin6_port);
    }
    std::string url_host = host.find(':') != std::string::npos ? "[" + host + "]" : host;
    std::string p = std::to_string(port);
    std::string& out = live_out(c_);
    const char* proto = tls_ ? "HTTPS" : "HTTP";
    const char* scheme = tls_ ? "https" : "http";
    out += std::string("Serving ") + proto + " on " + host + " port " + p + " (" + scheme + "://" + url_host + ":" + p +
           "/) ...\n";
#ifdef __SWITCH__
    // 0.0.0.0 is every address the console has; this is the one to type.
    std::string ip = platform::local_ip();
    if (!ip.empty() && host == "0.0.0.0") out += std::string("On this network: ") + scheme + "://" + ip + ":" + p + "/\n";
#endif
    live_out(c_);
    return -1;
}

// The certificate chain and its key, as load_cert_chain() takes them: the key
// from the chain's own file when there is no --tls-key.
int Serve::load_tls() {
    auto read = [&](const std::string& name, std::string& into) {
        std::string why, path = c_.path(name);
        if (vfs::is_dir(path)) why = "Is a directory";
        else if (vfs::read_file(path, into, 16u << 20, &why)) return true;
        live_err(c_, "serve: " + os_error(name, why) + "\n");
        return false;
    };
    std::string chain, key;
    if (!read(cert_, chain)) return 1;
    if (!has_key_) key = chain;
    else if (!read(key_, key)) return 1;
    std::string err;
    tls_ = tls::ServerContext::load(chain, key, has_pw_ ? &password_ : nullptr, {"http/1.1"}, err);
    if (!tls_) {
        // "cert: ..." or "key: ...": which file it is about.
        bool about_key = err.compare(0, 5, "key: ") == 0;
        std::string what = err.substr(err.find(": ") + 2);
        if (err.compare(0, 5, "tls: ") == 0) live_err(c_, "serve: " + what + "\n");
        else live_err(c_, "serve: " + (about_key && has_key_ ? key_ : cert_) + ": " + what + "\n");
        return 1;
    }
    return -1;
}

void Serve::accept_all() {
    while (conns_.size() < kMaxConns) {
        struct sockaddr_storage ss;
        socklen_t len = sizeof ss;
        int fd = accept(lfd_, (struct sockaddr*)&ss, &len);
        if (fd < 0) return;
        set_nonblock(fd);
        auto k = std::make_unique<Conn>();
        k->fd = fd;
        k->addr = numeric_host((struct sockaddr*)&ss, len);
        if (tls_) k->tls.reset(new tls::ServerConn(tls_, fd));
        conns_.push_back(std::move(k));
    }
}

void Serve::read_some(Conn& k) {
    while (k.in.size() < kMaxIn) {
        // TLS: a failed handshake drops the connection without a word, as
        // socketserver drops one whose accept() raised.
        ssize_t n = k.tls ? k.tls->read(rbuf_.data(), rbuf_.size()) : recv(k.fd, rbuf_.data(), rbuf_.size(), 0);
        if (n > 0) {
            k.in.append(rbuf_.data(), (size_t)n);
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
        k.eof = true;
        if (n < 0) drop(k);   // reset: nothing more can go out either
        return;
    }
}

void Serve::write_some(Conn& k) {
    while (!k.dead) {
        if (k.sent == k.out.size()) {
            k.out.clear();
            k.sent = 0;
            if (!k.file) return;
            k.out.resize(65536);
            size_t n = fread(&k.out[0], 1, k.out.size(), k.file);
            k.out.resize(n);
            if (n == 0) {
                fclose(k.file);
                k.file = nullptr;
                return;
            }
        }
        ssize_t n = k.tls ? k.tls->write(k.out.data() + k.sent, k.out.size() - k.sent)
                          : send(k.fd, k.out.data() + k.sent, k.out.size() - k.sent, MSG_NOSIGNAL);
        if (n > 0) {
            k.sent += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
        drop(k);
    }
}

// Answers what can be answered, sends what the socket takes, and closes the
// connection once its last answer is out.
void Serve::service(Conn& k) {
    for (int round = 0; round < 32 && !k.dead; round++) {
        bool more = false;
        while (!k.dead && !k.file && !k.close_after && k.out.size() - k.sent < kOutHigh) {
            if (handle_one(k) == kNeedMore) break;
            more = true;
        }
        bool had_file = k.file != nullptr;
        write_some(k);
        if (k.dead) return;
        if (k.sent == k.out.size() && !k.file) {
            if (k.close_after) {
                drop(k);
                return;
            }
            if (had_file) more = true;
        }
        if (!more) return;
    }
}

// ── Requests (BaseHTTPRequestHandler) ──

void Serve::log(const Conn& k, const std::string& msg) {
    struct tm l;
    int off = 0;
    broken_down((int64_t)time(nullptr), false, l, off);
    char date[64];
    snprintf(date, sizeof date, "%02d/%s/%04d %02d:%02d:%02d", l.tm_mday, kMonthNames[l.tm_mon % 12], l.tm_year + 1900,
             l.tm_hour, l.tm_min, l.tm_sec);
    live_err(c_, k.addr + " - - [" + date + "] " + utf8(log_escape(msg)) + "\n");
}

void Serve::send_response_only(Conn& k, Req& r, int code, const std::string& message) {
    if (r.version == "HTTP/0.9") return;
    std::string m = message.empty() ? status_text(code).first : message;
    k.out += protocol_ + " " + std::to_string(code) + " " + m + "\r\n";
}

void Serve::send_response(Conn& k, Req& r, int code, const std::string& message) {
    log(k, "\"" + r.requestline + "\" " + std::to_string(code) + " -");
    send_response_only(k, r, code, message);
    send_header(k, r, "Server", "SimpleHTTP/0.6 OpenCodeNX/" APP_VERSION);
    send_header(k, r, "Date", http_date((int64_t)time(nullptr)));
}

void Serve::send_header(Conn& k, Req& r, const std::string& key, const std::string& value) {
    if (r.version != "HTTP/0.9") k.out += key + ": " + value + "\r\n";
    if (ascii_lower(key) == "connection") {
        if (ascii_lower(value) == "close") r.close = true;
        else if (ascii_lower(value) == "keep-alive") r.close = false;
    }
}

void Serve::end_headers(Conn& k, Req& r) {
    if (r.version != "HTTP/0.9") k.out += "\r\n";
}

void Serve::send_error(Conn& k, Req& r, int code, const std::string& message, const std::string& explain) {
    auto text = status_text(code);
    std::string msg = message.empty() ? text.first : message;
    std::string exp = explain.empty() ? text.second : explain;
    log(k, "code " + std::to_string(code) + ", message " + msg);
    send_response(k, r, code, msg);
    send_header(k, r, "Connection", "close");
    std::string body;
    if (code >= 200 && code != 204 && code != 205 && code != 304) {
        std::string m = utf8(html_escape(msg)), e = utf8(html_escape(exp));
        int n = snprintf(nullptr, 0, kErrorPage, code, m.c_str(), code, e.c_str());
        if (n > 0) {
            body.resize((size_t)n + 1);
            snprintf(&body[0], body.size(), kErrorPage, code, m.c_str(), code, e.c_str());
            body.resize((size_t)n);
        }
        send_header(k, r, "Content-Type", "text/html;charset=utf-8");
        send_header(k, r, "Content-Length", std::to_string(body.size()));
    }
    end_headers(k, r);
    if (!(r.has_command && r.command == "HEAD") && !body.empty()) k.out += body;
}

// One request off the connection, answered; or kNeedMore when it isn't all
// there yet. readline(65537) as Python's buffered reader does it.
Serve::Step Serve::handle_one(Conn& k) {
    size_t pos = 0;
    // The next line from pos: false while it isn't all there.
    auto readline = [&](std::string& line) {
        size_t nl = k.in.find('\n', pos);
        size_t limit = kMaxLine + 1;
        size_t end;
        if (nl != std::string::npos && nl - pos < limit) end = nl + 1;
        else if (k.in.size() - pos >= limit) end = pos + limit;
        else if (k.eof) end = k.in.size();
        else return false;
        line = k.in.substr(pos, end - pos);
        pos = end;
        return true;
    };
    auto finish = [&](Req& r) {
        k.in.erase(0, pos);
        if (r.close) k.close_after = true;
        return kDone;
    };
    Req r;
    r.version = "HTTP/0.9";   // default_request_version
    std::string raw;
    if (!readline(raw)) return kNeedMore;
    if (raw.size() > kMaxLine) {
        r.version.clear();
        r.has_command = true;
        send_error(k, r, 414);
        return finish(r);
    }
    if (raw.empty()) return finish(r);   // the client closed: done
    // parse_request.
    std::string line = raw;
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) line.pop_back();
    r.requestline = line;
    std::vector<std::string> words = py_split(line);
    if (words.empty()) return finish(r);
    if (words.size() >= 3) {
        const std::string& version = words.back();
        bool ok = version.compare(0, 5, "HTTP/") == 0;
        long long major = 0, minor = 0;
        std::string base;
        if (ok) {
            base = version.substr(5);
            auto nums = split_on(base, '.');
            ok = nums.size() == 2;
            for (size_t i = 0; ok && i < 2; i++) {
                ok = !nums[i].empty() && nums[i].size() <= 10 &&
                     std::all_of(nums[i].begin(), nums[i].end(), is_digit);
                if (ok) (i ? minor : major) = std::stoll(nums[i]);
            }
        }
        if (!ok) {
            r.version.clear();
            send_error(k, r, 400, "Bad request version (" + py_repr(version) + ")");
            return finish(r);
        }
        r.version = version;
        if ((major > 1 || (major == 1 && minor >= 1)) && protocol_ >= "HTTP/1.1") r.close = false;
        if (major >= 2) {
            send_error(k, r, 505, "Invalid HTTP version (" + base + ")");
            return finish(r);
        }
    }
    if (words.size() < 2 || words.size() > 3) {
        r.version.clear();
        send_error(k, r, 400, "Bad request syntax (" + py_repr(line) + ")");
        return finish(r);
    }
    bool http09 = false;
    if (words.size() == 2) {
        r.close = true;
        if (words[0] != "GET") {
            r.version.clear();
            send_error(k, r, 400, "Bad HTTP/0.9 request type (" + py_repr(words[0]) + ")");
            return finish(r);
        }
        http09 = true;
    }
    r.command = words[0];
    r.has_command = true;
    r.path = words[1];
    if (r.path.compare(0, 2, "//") == 0) r.path = "/" + r.path.substr(r.path.find_first_not_of('/'));
    if (!http09) {
        // http.client.parse_headers: lines up to a blank one (or the end).
        std::string block;
        size_t count = 0;
        for (;;) {
            std::string hl;
            if (!readline(hl)) return kNeedMore;
            if (hl.size() > kMaxLine) {
                send_error(k, r, 431, "Line too long", "got more than 65536 bytes when reading header line");
                return finish(r);
            }
            block += hl;
            if (++count > kMaxHeaders) {
                send_error(k, r, 431, "Too many headers", "got more than 100 headers");
                return finish(r);
            }
            if (hl == "\r\n" || hl == "\n" || hl.empty()) break;
        }
        // The email parser: lines end at \r\n, \r or \n; the headers end at
        // the first line that isn't one.
        std::vector<std::string> lines;
        for (size_t i = 0; i < block.size();) {
            size_t j = block.find_first_of("\r\n", i);
            if (j == std::string::npos) {
                lines.push_back(block.substr(i));
                break;
            }
            size_t e = j + ((block[j] == '\r' && j + 1 < block.size() && block[j + 1] == '\n') ? 2 : 1);
            lines.push_back(block.substr(i, e - i));
            i = e;
        }
        auto header_line = [](const std::string& l) {
            if (l.compare(0, 5, "From ") == 0) return true;
            if (!l.empty() && (l[0] == ' ' || l[0] == '\t')) return true;
            for (unsigned char ch : l) {
                if (ch == ':') return true;
                if (ch < 0x21 || ch > 0x7e) return false;
            }
            return false;
        };
        bool have_last = false;
        for (size_t i = 0; i < lines.size(); i++) {
            const std::string& l = lines[i];
            if (!header_line(l)) break;
            if (l[0] == ' ' || l[0] == '\t') {
                if (have_last) r.headers.back().second += l;
                continue;
            }
            if (l.compare(0, 5, "From ") == 0) {
                have_last = false;
                continue;
            }
            size_t colon = l.find(':');
            if (colon == 0) {
                have_last = false;
                continue;
            }
            std::string v = l.substr(colon + 1);
            v.erase(0, v.find_first_not_of(" \t") == std::string::npos ? v.size() : v.find_first_not_of(" \t"));
            r.headers.emplace_back(l.substr(0, colon), v);
            have_last = true;
        }
        for (auto& h : r.headers)
            while (!h.second.empty() && (h.second.back() == '\r' || h.second.back() == '\n')) h.second.pop_back();
        const std::string* conn = r.header("Connection");
        std::string conntype = conn ? ascii_lower(*conn) : "";
        if (conntype == "close") r.close = true;
        else if (conntype == "keep-alive" && protocol_ >= "HTTP/1.1") r.close = false;
        const std::string* expect = r.header("Expect");
        if (expect && ascii_lower(*expect) == "100-continue" && protocol_ >= "HTTP/1.1" && r.version >= "HTTP/1.1") {
            send_response_only(k, r, 100, "");
            end_headers(k, r);
        }
    }
    if (r.command == "GET" || r.command == "HEAD") send_head(k, r);
    else send_error(k, r, 501, "Unsupported method (" + py_repr(r.command) + ")");
    return finish(r);
}

// ── Files (SimpleHTTPRequestHandler) ──

std::string Serve::translate_path(const std::string& path) const {
    std::string p = path.substr(0, path.find('#'));
    p = p.substr(0, p.find('?'));
    p = unquote(p);
    bool trailing_slash = !p.empty() && p.back() == '/';
    std::string out = dir_;
    for (const std::string& w : path_words(p)) out += (out.empty() || out.back() == '/' ? "" : "/") + w;
    if (trailing_slash) out += '/';
    return out;
}

void Serve::send_head(Conn& k, Req& r) {
    std::string vpath = translate_path(r.path);
    auto strip = [](std::string s) {
        while (s.size() > 1 && s.back() == '/') s.pop_back();
        return s;
    };
    auto is_dir = [&](const std::string& p) { return p.find('\0') == std::string::npos && vfs::is_dir(strip(p)); };
    auto is_file = [&](const std::string& p) { return p.find('\0') == std::string::npos && vfs::is_file(p); };
    if (is_dir(vpath)) {
        // urlsplit(self.path)
        std::string url = r.path, scheme, netloc, query, fragment;
        url.erase(0, std::min(url.size(), url.find_first_not_of(std::string("\x01\x02\x03\x04\x05\x06\x07\x08\x0b\x0c\x0e\x0f\x10\x11\x12\x13\x14\x15\x16\x17\x18\x19\x1a\x1b\x1c\x1d\x1e\x1f ", 30))));
        size_t colon = url.find(':');
        if (colon != std::string::npos && colon > 0 && isalpha((unsigned char)url[0]) && (unsigned char)url[0] < 0x80) {
            bool ok = true;
            for (size_t i = 0; i < colon; i++) {
                unsigned char ch = (unsigned char)url[i];
                if (!(isalnum(ch) && ch < 0x80) && ch != '+' && ch != '-' && ch != '.') ok = false;
            }
            if (ok) {
                scheme = ascii_lower(url.substr(0, colon));
                url = url.substr(colon + 1);
            }
        }
        if (url.compare(0, 2, "//") == 0) {
            size_t e = url.find_first_of("/?#", 2);
            netloc = url.substr(2, e == std::string::npos ? std::string::npos : e - 2);
            url = e == std::string::npos ? "" : url.substr(e);
        }
        size_t hash = url.find('#');
        if (hash != std::string::npos) fragment = url.substr(hash + 1), url = url.substr(0, hash);
        size_t qm = url.find('?');
        if (qm != std::string::npos) query = url.substr(qm + 1), url = url.substr(0, qm);
        if (!(ends_with(url, "/") || ends_with(url, "%2f") || ends_with(url, "%2F"))) {
            send_response(k, r, 301);
            // urlunsplit((scheme, netloc, path + '/', query, fragment))
            static const char* const kNetloc[] = {"",      "ftp",    "http",  "gopher", "nntp",   "telnet",  "imap",
                                                  "wais",  "file",   "mms",   "https",  "shttp",  "snews",   "prospero",
                                                  "rtsp",  "rtsps",  "rtspu", "rsync",  "svn",    "svn+ssh", "sftp",
                                                  "nfs",   "git",    "git+ssh", "ws",   "wss",    "itms-services"};
            std::string u = url + "/";
            bool uses_netloc = false;
            for (const char* s : kNetloc)
                if (scheme == s) uses_netloc = true;
            bool with_netloc = !netloc.empty() || (!scheme.empty() && uses_netloc && u[0] == '/');
            if (with_netloc) {
                if (u[0] != '/') u = "/" + u;
                u = "//" + netloc + u;
            } else if (u.compare(0, 2, "//") == 0) {
                u = "//" + u;
            }
            if (!scheme.empty()) u = scheme + ":" + u;
            if (!query.empty()) u += "?" + query;
            if (!fragment.empty()) u += "#" + fragment;
            send_header(k, r, "Location", u);
            send_header(k, r, "Content-Length", "0");
            end_headers(k, r);
            return;
        }
        bool found = false;
        for (const char* index : {"index.html", "index.htm"}) {
            std::string f = vpath + (vpath.back() == '/' ? "" : "/") + index;
            if (is_file(f)) {
                vpath = f;
                found = true;
                break;
            }
        }
        if (!found) {
            list_directory(k, r, vpath);
            return;
        }
    }
    std::string ctype = guess_type(vpath);
    if (!vpath.empty() && vpath.back() == '/') {
        send_error(k, r, 404, "File not found");
        return;
    }
    FILE* f = vpath.find('\0') == std::string::npos ? fopen(vfs::real(vpath).c_str(), "rb") : nullptr;
    struct stat st;
    if (!f || fstat(fileno(f), &st) != 0 || S_ISDIR(st.st_mode)) {
        if (f) fclose(f);
        send_error(k, r, 404, "File not found");
        return;
    }
    int64_t mtime = (int64_t)st.st_mtime;
    const std::string* ims = r.header("If-Modified-Since");
    if (ims && !r.header("If-None-Match")) {
        PDate d;
        if (parsedate_tz(*ims, d) && valid_date(d) && (!d.has_tz || d.tz == 0) &&
            mtime <= utc_seconds(d.y, d.mo, d.d, d.h, d.mi, d.s)) {
            send_response(k, r, 304);
            end_headers(k, r);
            fclose(f);
            return;
        }
    }
    send_response(k, r, 200);
    send_header(k, r, "Content-type", ctype);
    send_header(k, r, "Content-Length", std::to_string((long long)st.st_size));
    send_header(k, r, "Last-Modified", http_date(mtime));
    end_headers(k, r);
    if (r.command == "GET") k.file = f;
    else fclose(f);
}

void Serve::list_directory(Conn& k, Req& r, const std::string& vpath) {
    std::vector<vfs::Entry> entries;
    if (!vfs::list_dir(vpath.size() > 1 && vpath.back() == '/' ? vpath.substr(0, vpath.size() - 1) : vpath, entries)) {
        send_error(k, r, 404, "No permission to list directory");
        return;
    }
    std::stable_sort(entries.begin(), entries.end(),
                     [](const vfs::Entry& a, const vfs::Entry& b) { return ascii_lower(a.name) < ascii_lower(b.name); });
    std::string displaypath = r.path.substr(0, r.path.find('#'));
    displaypath = html_escape(unquote(displaypath.substr(0, displaypath.find('?'))));
    std::string title = "Directory listing for " + displaypath;
    std::string body =
        "<!DOCTYPE HTML>\n<html lang=\"en\">\n<head>\n<meta charset=\"utf-8\">\n"
        "<style type=\"text/css\">\n:root {\ncolor-scheme: light dark;\n}\n</style>\n"
        "<title>" + title + "</title>\n</head>\n<body>\n<h1>" + title + "</h1>\n<hr>\n<ul>\n";
    std::string dir = vpath.back() == '/' ? vpath : vpath + "/";
    for (auto& e : entries) {
        std::string display = e.name, link = e.name;
        if (e.is_dir) display += "/", link += "/";
#ifndef __SWITCH__
        struct stat lst;
        if (lstat(vfs::real(dir + e.name).c_str(), &lst) == 0 && S_ISLNK(lst.st_mode)) display = e.name + "@";
#endif
        body += "<li><a href=\"" + quote(link) + "\">" + html_escape(display) + "</a></li>\n";
    }
    body += "</ul>\n<hr>\n</body>\n</html>\n";
    send_response(k, r, 200);
    send_header(k, r, "Content-type", "text/html; charset=utf-8");
    send_header(k, r, "Content-Length", std::to_string(body.size()));
    end_headers(k, r);
    if (r.command == "GET") k.out += body;
}

int Serve::main(const std::vector<std::string>& args) {
    int rc = parse(args);
    if (rc >= 0) return rc;
    if (cgi_) {
        live_err(c_, "serve: --cgi: CGI scripts can't run here (they need a process of their own)\n");
        return 1;
    }
    dir_ = c_.path(dir_.empty() ? "." : dir_);
    rc = listen_on();
    if (rc >= 0) return rc;
    std::vector<struct pollfd> pfd;
    for (;;) {
        if (!c_.alive()) break;
        pfd.clear();
        pfd.push_back({lfd_, (short)(conns_.size() < kMaxConns ? POLLIN : 0), 0});
        bool tls_ready = false;   // clear text that TLS has read already
        for (auto& k : conns_) {
            short ev = 0;
            if (!k->eof && !k->close_after && k->in.size() < kMaxIn) ev |= POLLIN;
            if (k->sent < k->out.size()) ev |= POLLOUT;
            if (k->tls && k->tls->wants_write()) ev |= POLLOUT;
            if (k->tls && k->in.size() < kMaxIn && k->tls->pending()) tls_ready = true;
            pfd.push_back({k->fd, ev, 0});
        }
        int n = poll(pfd.data(), (nfds_t)pfd.size(), tls_ready ? 0 : 100);
        if (n < 0 && errno != EINTR) {
            live_err(c_, std::string("serve: poll: ") + strerror(errno) + "\n");
            return 1;
        }
        size_t existing = conns_.size();
        for (size_t i = 0; (n > 0 || tls_ready) && i < existing; i++) {
            Conn& k = *conns_[i];
            short re = pfd[i + 1].revents;
            // TLS reads on either readiness: the handshake (or a ticket) may
            // have been waiting to send.
            bool tls_more = k.tls && k.in.size() < kMaxIn && k.tls->pending();
            if ((re & (POLLIN | POLLHUP | POLLERR)) || (k.tls && re) || tls_more) read_some(k);
            if (re || tls_more) service(k);
        }
        if (n > 0 && (pfd[0].revents & POLLIN)) accept_all();
        // A new connection may already have its request waiting.
        for (size_t i = existing; i < conns_.size(); i++) {
            read_some(*conns_[i]);
            service(*conns_[i]);
        }
        conns_.erase(std::remove_if(conns_.begin(), conns_.end(), [](const std::unique_ptr<Conn>& k) { return k->dead; }),
                     conns_.end());
    }
    for (auto& k : conns_) drop(*k);
    conns_.clear();
    if (c_.sh->killed.load()) return 143;   // kill: gone without a word, as Python is
    live_out(c_) += "\nKeyboard interrupt received, exiting.\n";
    live_out(c_);
    return 0;
}

}  // namespace

std::string mime_type(const std::string& path) { return guess_type(path); }

int c_serve(Cmd& c) {
    auto s = std::make_unique<Serve>(c);
    return s->main(c.args);
}

}  // namespace oc::nxsh
