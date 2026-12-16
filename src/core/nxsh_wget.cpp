// nxsh_wget.cpp — wget on libcurl, as GNU Wget 1.21 behaves: its options
// (long ones, their abbreviations and --no- forms, short clusters, -nv -nc
// -nd -nH -np, -e with .wgetrc commands), its file names (.1 .2 …, -x -nH
// --cut-dirs -P -E --content-disposition, query strings, the OS's
// --restrict-file-names), -c to resume, -N, -S, --spider, -O, -i, retries,
// its log (-v, -nv, -q, -o, -a) with dots or, at a terminal, a bar, its
// exit codes, and recursive retrieval: -r -l -np -A -R -D -H -I -X -L -p -k
// -K -m and robots.txt. Written from Wget's manual and its observed
// output (tests/shell/wget.sh compares the two); no code of Wget is used.
#include <curl/curl.h>
#include <netdb.h>
#include <sys/socket.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <set>
#include <thread>

#include "http.hpp"
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_regex.hpp"
#include "nxsh_tty.hpp"
#include "updater.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {
namespace {

constexpr int kInf = -1;

// ── Options ──

enum Id {
    W_VERSION = 1, W_HELP, W_BACKGROUND, W_EXECUTE, W_OUTPUT_FILE, W_APPEND_OUTPUT, W_DEBUG, W_QUIET, W_VERBOSE,
    W_NO_VERBOSE, W_INPUT_FILE, W_FORCE_HTML, W_BASE, W_TRIES, W_RETRY_CONNREFUSED, W_RETRY_ON_HTTP_ERROR,
    W_OUTPUT_DOCUMENT, W_NO_CLOBBER, W_BACKUPS, W_CONTINUE, W_START_POS, W_PROGRESS, W_SHOW_PROGRESS, W_TIMESTAMPING,
    W_NO_IMS, W_NO_SERVER_TS, W_SERVER_RESPONSE, W_SPIDER, W_TIMEOUT, W_DNS_TIMEOUT, W_CONNECT_TIMEOUT,
    W_READ_TIMEOUT, W_WAIT, W_WAITRETRY, W_RANDOM_WAIT, W_NO_PROXY, W_QUOTA, W_LIMIT_RATE, W_USER, W_PASSWORD,
    W_ASK_PASSWORD, W_MAX_REDIRECT, W_NO_DIRECTORIES, W_FORCE_DIRECTORIES, W_NO_HOST_DIRECTORIES,
    W_PROTOCOL_DIRECTORIES, W_DIRECTORY_PREFIX, W_CUT_DIRS, W_HTTP_USER, W_HTTP_PASSWORD, W_NO_CACHE,
    W_DEFAULT_PAGE, W_ADJUST_EXTENSION, W_IGNORE_LENGTH, W_HEADER, W_COMPRESSION, W_PROXY_USER, W_PROXY_PASSWORD,
    W_REFERER, W_SAVE_HEADERS, W_USER_AGENT, W_NO_KEEP_ALIVE, W_NO_COOKIES, W_LOAD_COOKIES, W_SAVE_COOKIES,
    W_KEEP_SESSION_COOKIES, W_POST_DATA, W_POST_FILE, W_METHOD, W_BODY_DATA, W_BODY_FILE, W_CONTENT_DISPOSITION,
    W_CONTENT_ON_ERROR, W_AUTH_NO_CHALLENGE, W_TRUST_SERVER_NAMES, W_NO_CHECK_CERT, W_CA_CERT, W_HTTPS_ONLY,
    W_RECURSIVE, W_LEVEL, W_DELETE_AFTER, W_CONVERT_LINKS, W_CONVERT_FILE_ONLY, W_BACKUP_CONVERTED, W_MIRROR,
    W_PAGE_REQUISITES, W_ACCEPT, W_REJECT, W_ACCEPT_REGEX, W_REJECT_REGEX, W_DOMAINS, W_EXCLUDE_DOMAINS,
    W_SPAN_HOSTS, W_RELATIVE, W_INCLUDE_DIRS, W_EXCLUDE_DIRS, W_NO_PARENT, W_IGNORE_CASE, W_FOLLOW_TAGS,
    W_IGNORE_TAGS, W_RESTRICT, W_IGNORE_ARG, W_IGNORE_FLAG
};

struct Def {
    const char* name;
    char sh;
    bool arg;
    int id;
};

const Def kDefs[] = {
    {"version", 'V', false, W_VERSION}, {"help", 'h', false, W_HELP}, {"background", 'b', false, W_BACKGROUND},
    {"execute", 'e', true, W_EXECUTE}, {"output-file", 'o', true, W_OUTPUT_FILE},
    {"append-output", 'a', true, W_APPEND_OUTPUT}, {"debug", 'd', false, W_DEBUG}, {"quiet", 'q', false, W_QUIET},
    {"verbose", 'v', false, W_VERBOSE}, {"no-verbose", 0, false, W_NO_VERBOSE}, {"report-speed", 0, true, W_IGNORE_ARG},
    {"input-file", 'i', true, W_INPUT_FILE}, {"force-html", 'F', false, W_FORCE_HTML}, {"base", 'B', true, W_BASE},
    {"config", 0, true, W_IGNORE_ARG}, {"no-config", 0, false, W_IGNORE_FLAG}, {"rejected-log", 0, true, W_IGNORE_ARG},
    {"tries", 't', true, W_TRIES}, {"retry-connrefused", 0, false, W_RETRY_CONNREFUSED},
    {"retry-on-http-error", 0, true, W_RETRY_ON_HTTP_ERROR}, {"output-document", 'O', true, W_OUTPUT_DOCUMENT},
    {"no-clobber", 0, false, W_NO_CLOBBER}, {"backups", 0, true, W_BACKUPS}, {"continue", 'c', false, W_CONTINUE},
    {"start-pos", 0, true, W_START_POS}, {"progress", 0, true, W_PROGRESS}, {"show-progress", 0, false, W_SHOW_PROGRESS},
    {"timestamping", 'N', false, W_TIMESTAMPING}, {"no-if-modified-since", 0, false, W_NO_IMS},
    {"if-modified-since", 0, false, W_IGNORE_FLAG}, {"no-use-server-timestamps", 0, false, W_NO_SERVER_TS},
    {"server-response", 'S', false, W_SERVER_RESPONSE}, {"spider", 0, false, W_SPIDER}, {"timeout", 'T', true, W_TIMEOUT},
    {"dns-timeout", 0, true, W_DNS_TIMEOUT}, {"connect-timeout", 0, true, W_CONNECT_TIMEOUT},
    {"read-timeout", 0, true, W_READ_TIMEOUT}, {"wait", 'w', true, W_WAIT}, {"waitretry", 0, true, W_WAITRETRY},
    {"random-wait", 0, false, W_RANDOM_WAIT}, {"no-proxy", 0, false, W_NO_PROXY}, {"quota", 'Q', true, W_QUOTA},
    {"bind-address", 0, true, W_IGNORE_ARG}, {"bind-dns-address", 0, true, W_IGNORE_ARG},
    {"dns-servers", 0, true, W_IGNORE_ARG}, {"limit-rate", 0, true, W_LIMIT_RATE}, {"no-dns-cache", 0, false, W_IGNORE_FLAG},
    {"restrict-file-names", 0, true, W_RESTRICT}, {"ignore-case", 0, false, W_IGNORE_CASE},
    {"inet4-only", '4', false, W_IGNORE_FLAG}, {"inet6-only", '6', false, W_IGNORE_FLAG},
    {"prefer-family", 0, true, W_IGNORE_ARG}, {"user", 0, true, W_USER}, {"password", 0, true, W_PASSWORD},
    {"ask-password", 0, false, W_ASK_PASSWORD}, {"use-askpass", 0, true, W_IGNORE_ARG}, {"no-iri", 0, false, W_IGNORE_FLAG},
    {"iri", 0, false, W_IGNORE_FLAG}, {"local-encoding", 0, true, W_IGNORE_ARG}, {"remote-encoding", 0, true, W_IGNORE_ARG},
    {"unlink", 0, false, W_IGNORE_FLAG}, {"xattr", 0, false, W_IGNORE_FLAG}, {"no-netrc", 0, false, W_IGNORE_FLAG},
    {"no-directories", 0, false, W_NO_DIRECTORIES}, {"force-directories", 'x', false, W_FORCE_DIRECTORIES},
    {"no-host-directories", 0, false, W_NO_HOST_DIRECTORIES}, {"protocol-directories", 0, false, W_PROTOCOL_DIRECTORIES},
    {"directory-prefix", 'P', true, W_DIRECTORY_PREFIX}, {"cut-dirs", 0, true, W_CUT_DIRS},
    {"http-user", 0, true, W_HTTP_USER}, {"http-password", 0, true, W_HTTP_PASSWORD}, {"no-cache", 0, false, W_NO_CACHE},
    {"default-page", 0, true, W_DEFAULT_PAGE}, {"adjust-extension", 'E', false, W_ADJUST_EXTENSION},
    {"html-extension", 0, false, W_ADJUST_EXTENSION}, {"ignore-length", 0, false, W_IGNORE_LENGTH},
    {"header", 0, true, W_HEADER}, {"compression", 0, true, W_COMPRESSION}, {"max-redirect", 0, true, W_MAX_REDIRECT},
    {"proxy-user", 0, true, W_PROXY_USER}, {"proxy-password", 0, true, W_PROXY_PASSWORD}, {"referer", 0, true, W_REFERER},
    {"save-headers", 0, false, W_SAVE_HEADERS}, {"user-agent", 'U', true, W_USER_AGENT},
    {"no-http-keep-alive", 0, false, W_NO_KEEP_ALIVE}, {"no-cookies", 0, false, W_NO_COOKIES},
    {"load-cookies", 0, true, W_LOAD_COOKIES}, {"save-cookies", 0, true, W_SAVE_COOKIES},
    {"keep-session-cookies", 0, false, W_KEEP_SESSION_COOKIES}, {"post-data", 0, true, W_POST_DATA},
    {"post-file", 0, true, W_POST_FILE}, {"method", 0, true, W_METHOD}, {"body-data", 0, true, W_BODY_DATA},
    {"body-file", 0, true, W_BODY_FILE}, {"content-disposition", 0, false, W_CONTENT_DISPOSITION},
    {"content-on-error", 0, false, W_CONTENT_ON_ERROR}, {"auth-no-challenge", 0, false, W_AUTH_NO_CHALLENGE},
    {"trust-server-names", 0, false, W_TRUST_SERVER_NAMES}, {"secure-protocol", 0, true, W_IGNORE_ARG},
    {"https-only", 0, false, W_HTTPS_ONLY}, {"no-check-certificate", 0, false, W_NO_CHECK_CERT},
    {"check-certificate", 0, false, W_IGNORE_FLAG}, {"certificate", 0, true, W_IGNORE_ARG},
    {"certificate-type", 0, true, W_IGNORE_ARG}, {"private-key", 0, true, W_IGNORE_ARG},
    {"private-key-type", 0, true, W_IGNORE_ARG}, {"ca-certificate", 0, true, W_CA_CERT},
    {"ca-directory", 0, true, W_IGNORE_ARG}, {"crl-file", 0, true, W_IGNORE_ARG}, {"pinnedpubkey", 0, true, W_IGNORE_ARG},
    {"random-file", 0, true, W_IGNORE_ARG}, {"egd-file", 0, true, W_IGNORE_ARG}, {"ciphers", 0, true, W_IGNORE_ARG},
    {"no-hsts", 0, false, W_IGNORE_FLAG}, {"hsts-file", 0, true, W_IGNORE_ARG}, {"ftp-user", 0, true, W_USER},
    {"ftp-password", 0, true, W_PASSWORD}, {"no-remove-listing", 0, false, W_IGNORE_FLAG},
    {"no-glob", 0, false, W_IGNORE_FLAG}, {"no-passive-ftp", 0, false, W_IGNORE_FLAG},
    {"preserve-permissions", 0, false, W_IGNORE_FLAG}, {"retr-symlinks", 0, false, W_IGNORE_FLAG},
    {"recursive", 'r', false, W_RECURSIVE}, {"level", 'l', true, W_LEVEL}, {"delete-after", 0, false, W_DELETE_AFTER},
    {"convert-links", 'k', false, W_CONVERT_LINKS}, {"convert-file-only", 0, false, W_CONVERT_FILE_ONLY},
    {"backup-converted", 'K', false, W_BACKUP_CONVERTED}, {"mirror", 'm', false, W_MIRROR},
    {"page-requisites", 'p', false, W_PAGE_REQUISITES}, {"strict-comments", 0, false, W_IGNORE_FLAG},
    {"accept", 'A', true, W_ACCEPT}, {"reject", 'R', true, W_REJECT}, {"accept-regex", 0, true, W_ACCEPT_REGEX},
    {"reject-regex", 0, true, W_REJECT_REGEX}, {"regex-type", 0, true, W_IGNORE_ARG}, {"domains", 'D', true, W_DOMAINS},
    {"exclude-domains", 0, true, W_EXCLUDE_DOMAINS}, {"follow-ftp", 0, false, W_IGNORE_FLAG},
    {"follow-tags", 0, true, W_FOLLOW_TAGS}, {"ignore-tags", 0, true, W_IGNORE_TAGS}, {"span-hosts", 'H', false, W_SPAN_HOSTS},
    {"relative", 'L', false, W_RELATIVE}, {"include-directories", 'I', true, W_INCLUDE_DIRS},
    {"exclude-directories", 'X', true, W_EXCLUDE_DIRS}, {"no-parent", 0, false, W_NO_PARENT},
};

struct W {
    int verbosity = 2;   // 0 -q, 1 -nv, 2 -v
    std::string log_file;
    bool log_append = false, background = false;
    std::vector<std::string> urls;
    std::string input_file, base;
    bool force_html = false;
    int tries = 20;
    bool retry_connrefused = false;
    std::set<int> retry_http;
    std::string output_doc;
    bool has_output_doc = false, no_clobber = false, cont = false;
    long long start_pos = -1;
    int backups = 0;
    std::string progress;
    bool show_progress = false, timestamping = false, use_ims = true, server_ts = true;
    bool server_response = false, spider = false;
    double dns_timeout = 0, connect_timeout = 0, read_timeout = 900, wait = 0, waitretry = 10;
    bool random_wait = false, use_proxy = true;
    long long quota = 0, limit_rate = 0;
    std::string user, password, http_user, http_password, proxy_user, proxy_password;
    bool has_password = false, has_http_password = false, ask_password = false;
    int max_redirect = 20;
    bool no_dirs = false, force_dirs = false, no_host_dirs = false, proto_dirs = false;
    std::string prefix;
    int cut_dirs = 0;
    std::string default_page = "index.html";
    bool adjust_ext = false, ignore_length = false, save_headers = false, no_cache = false;
    std::vector<std::string> headers;
    std::string referer, ua;
    bool has_ua = false, cookies = true, keep_session_cookies = false;
    std::string load_cookies, save_cookies;
    std::string method, body, body_file;
    bool has_body = false;
    bool content_disposition = false, content_on_error = false, auth_no_challenge = false, trust_server_names = false;
    std::string compression = "none";
    bool keep_alive = true, check_cert = true, https_only = false;
    std::string ca_cert;
    bool recursive = false;
    int level = 5;
    bool delete_after = false, convert_links = false, convert_file_only = false, backup_converted = false;
    bool page_requisites = false;
    std::vector<std::string> accept, reject, domains, exclude_domains, include_dirs, exclude_dirs, follow_tags, ignore_tags;
    std::string accept_regex, reject_regex;
    bool span_hosts = false, relative_only = false, no_parent = false, ignore_case = false, robots = true;
#ifdef __SWITCH__
    bool r_windows = true;   // FAT and exFAT take neither ':' nor '?'
#else
    bool r_windows = false;
#endif
    bool r_nocontrol = false, r_ascii = false, r_lower = false, r_upper = false;
    std::string http_proxy, https_proxy, no_proxy;
    bool proxy_set = false;
    bool want_help = false, want_version = false;
};

const char* const kUsage = "Usage: wget [OPTION]... [URL]...\n\nTry `wget --help' for more options.\n";

long long size_arg(const std::string& v) {
    double n = atof(v.c_str());
    char u = v.empty() ? 0 : (char)tolower((unsigned char)v.back());
    if (u == 'k') n *= 1024;
    else if (u == 'm') n *= 1024 * 1024;
    else if (u == 'g') n *= 1024.0 * 1024 * 1024;
    return (long long)n;
}

void add_list(std::vector<std::string>& to, const std::string& v) {
    for (auto& s : split(v, ',', false)) to.push_back(s);
}

bool on_off(const std::string& v, bool& out) {
    std::string l = to_lower(trim(v));
    if (l == "on" || l == "1" || l == "yes" || l == "true") out = true;
    else if (l == "off" || l == "0" || l == "no" || l == "false") out = false;
    else return false;
    return true;
}

int parse_args(Cmd& c, W& w, const std::vector<std::string>& args);

// Applies one option. `on` is false for --no-NAME.
int apply(Cmd& c, W& w, int id, const std::string& v, bool on) {
    switch (id) {
    case W_VERSION: w.want_version = true; break;
    case W_HELP: w.want_help = true; break;
    case W_BACKGROUND: w.background = on; break;
    case W_EXECUTE: {
        // .wgetrc commands: "name = value"; a name is an option's long name
        // with '_' for '-' (robots, use_proxy and the proxies are wgetrc's own).
        size_t eq = v.find('=');
        std::string name = to_lower(trim(v.substr(0, eq))), val = eq == std::string::npos ? "" : trim(v.substr(eq + 1));
        name.erase(std::remove(name.begin(), name.end(), '-'), name.end());
        bool b = false;
        if (name == "robots") {
            if (!on_off(val, w.robots)) return c.fail(std::string("robots: Invalid boolean '") + val + "'; use 'on' or 'off'.", 2);
            break;
        }
        if (name == "useproxy") { if (on_off(val, b)) w.use_proxy = b; break; }
        if (name == "httpproxy") { w.http_proxy = val; w.proxy_set = true; break; }
        if (name == "httpsproxy") { w.https_proxy = val; w.proxy_set = true; break; }
        if (name == "noproxy") { w.no_proxy = val; break; }
        if (name == "checkcertificate") { if (on_off(val, b)) w.check_cert = b; break; }
        if (name == "verbose") { if (on_off(val, b)) w.verbosity = b ? 2 : 1; break; }
        if (name == "quiet") { if (on_off(val, b) && b) w.verbosity = 0; break; }
        for (const Def& d : kDefs) {
            std::string n = d.name;
            n.erase(std::remove(n.begin(), n.end(), '-'), n.end());
            if (n != name) continue;
            if (d.arg) return apply(c, w, d.id, val, true);
            if (!on_off(val, b)) {
                live_err(c, "wget: " + name + ": Invalid boolean '" + val + "'; use 'on' or 'off'.\n");
                return 2;
            }
            return apply(c, w, d.id, "", b);
        }
        live_err(c, "wget: Unknown command '" + trim(v.substr(0, eq)) + "'.\n");
        return 2;
    }
    case W_OUTPUT_FILE: w.log_file = v; w.log_append = false; break;
    case W_APPEND_OUTPUT: w.log_file = v; w.log_append = true; break;
    case W_DEBUG: if (on) w.verbosity = 2; break;
    case W_QUIET: w.verbosity = on ? 0 : 2; break;
    case W_VERBOSE: w.verbosity = on ? 2 : 1; break;
    case W_NO_VERBOSE: w.verbosity = on ? 1 : 2; break;
    case W_INPUT_FILE: w.input_file = v; break;
    case W_FORCE_HTML: w.force_html = on; break;
    case W_BASE: w.base = v; break;
    case W_TRIES: w.tries = (v == "inf" || atoi(v.c_str()) == 0) ? kInf : atoi(v.c_str()); break;
    case W_RETRY_CONNREFUSED: w.retry_connrefused = on; break;
    case W_RETRY_ON_HTTP_ERROR:
        for (auto& s : split(v, ',', false)) w.retry_http.insert(atoi(s.c_str()));
        break;
    case W_OUTPUT_DOCUMENT: w.output_doc = v; w.has_output_doc = true; break;
    case W_NO_CLOBBER: w.no_clobber = on; break;
    case W_BACKUPS: w.backups = atoi(v.c_str()); break;
    case W_CONTINUE: w.cont = on; break;
    case W_START_POS: w.start_pos = size_arg(v); break;
    case W_PROGRESS: w.progress = to_lower(v); break;
    case W_SHOW_PROGRESS: w.show_progress = on; break;
    case W_TIMESTAMPING: w.timestamping = on; break;
    case W_NO_IMS: w.use_ims = !on; break;
    case W_NO_SERVER_TS: w.server_ts = !on; break;
    case W_SERVER_RESPONSE: w.server_response = on; break;
    case W_SPIDER: w.spider = on; break;
    case W_TIMEOUT: w.dns_timeout = w.connect_timeout = w.read_timeout = atof(v.c_str()); break;
    case W_DNS_TIMEOUT: w.dns_timeout = atof(v.c_str()); break;
    case W_CONNECT_TIMEOUT: w.connect_timeout = atof(v.c_str()); break;
    case W_READ_TIMEOUT: w.read_timeout = atof(v.c_str()); break;
    case W_WAIT: w.wait = atof(v.c_str()); break;
    case W_WAITRETRY: w.waitretry = atof(v.c_str()); break;
    case W_RANDOM_WAIT: w.random_wait = on; break;
    case W_NO_PROXY: w.use_proxy = !on; break;
    case W_QUOTA: w.quota = v == "inf" ? 0 : size_arg(v); break;
    case W_LIMIT_RATE: w.limit_rate = size_arg(v); break;
    case W_USER: w.user = v; break;
    case W_PASSWORD: w.password = v; w.has_password = true; break;
    case W_ASK_PASSWORD: w.ask_password = on; break;
    case W_MAX_REDIRECT: w.max_redirect = atoi(v.c_str()); break;
    case W_NO_DIRECTORIES: w.no_dirs = on; break;
    case W_FORCE_DIRECTORIES: w.force_dirs = on; break;
    case W_NO_HOST_DIRECTORIES: w.no_host_dirs = on; break;
    case W_PROTOCOL_DIRECTORIES: w.proto_dirs = on; break;
    case W_DIRECTORY_PREFIX: w.prefix = v; break;
    case W_CUT_DIRS: w.cut_dirs = atoi(v.c_str()); break;
    case W_HTTP_USER: w.http_user = v; break;
    case W_HTTP_PASSWORD: w.http_password = v; w.has_http_password = true; break;
    case W_NO_CACHE: w.no_cache = on; break;
    case W_DEFAULT_PAGE: w.default_page = v; break;
    case W_ADJUST_EXTENSION: w.adjust_ext = on; break;
    case W_IGNORE_LENGTH: w.ignore_length = on; break;
    case W_HEADER:
        if (v.empty()) w.headers.clear();
        else w.headers.push_back(v);
        break;
    case W_COMPRESSION: w.compression = to_lower(v); break;
    case W_PROXY_USER: w.proxy_user = v; break;
    case W_PROXY_PASSWORD: w.proxy_password = v; break;
    case W_REFERER: w.referer = v; break;
    case W_SAVE_HEADERS: w.save_headers = on; break;
    case W_USER_AGENT: w.ua = v; w.has_ua = true; break;
    case W_NO_KEEP_ALIVE: w.keep_alive = !on; break;
    case W_NO_COOKIES: w.cookies = !on; break;
    case W_LOAD_COOKIES: w.load_cookies = v; break;
    case W_SAVE_COOKIES: w.save_cookies = v; break;
    case W_KEEP_SESSION_COOKIES: w.keep_session_cookies = on; break;
    case W_POST_DATA: w.method = "POST"; w.body = v; w.has_body = true; w.body_file.clear(); break;
    case W_POST_FILE: w.method = "POST"; w.body_file = v; w.has_body = true; break;
    case W_METHOD: {
        w.method = v;
        for (char& ch : w.method) ch = (char)toupper((unsigned char)ch);
        break;
    }
    case W_BODY_DATA: w.body = v; w.has_body = true; w.body_file.clear(); break;
    case W_BODY_FILE: w.body_file = v; w.has_body = true; break;
    case W_CONTENT_DISPOSITION: w.content_disposition = on; break;
    case W_CONTENT_ON_ERROR: w.content_on_error = on; break;
    case W_AUTH_NO_CHALLENGE: w.auth_no_challenge = on; break;
    case W_TRUST_SERVER_NAMES: w.trust_server_names = on; break;
    case W_NO_CHECK_CERT: w.check_cert = !on; break;
    case W_CA_CERT: w.ca_cert = v; break;
    case W_HTTPS_ONLY: w.https_only = on; break;
    case W_RECURSIVE: w.recursive = on; break;
    case W_LEVEL: w.level = (v == "inf" || atoi(v.c_str()) == 0) ? kInf : atoi(v.c_str()); break;
    case W_DELETE_AFTER: w.delete_after = on; break;
    case W_CONVERT_LINKS: w.convert_links = on; break;
    case W_CONVERT_FILE_ONLY: w.convert_file_only = on; if (on) w.convert_links = true; break;
    case W_BACKUP_CONVERTED: w.backup_converted = on; break;
    case W_MIRROR:
        if (on) {
            w.recursive = true;
            w.timestamping = true;
            w.level = kInf;
        }
        break;
    case W_PAGE_REQUISITES: w.page_requisites = on; break;
    case W_ACCEPT: add_list(w.accept, v); break;
    case W_REJECT: add_list(w.reject, v); break;
    case W_ACCEPT_REGEX: w.accept_regex = v; break;
    case W_REJECT_REGEX: w.reject_regex = v; break;
    case W_DOMAINS: add_list(w.domains, v); break;
    case W_EXCLUDE_DOMAINS: add_list(w.exclude_domains, v); break;
    case W_SPAN_HOSTS: w.span_hosts = on; break;
    case W_RELATIVE: w.relative_only = on; break;
    case W_INCLUDE_DIRS: add_list(w.include_dirs, v); break;
    case W_EXCLUDE_DIRS: add_list(w.exclude_dirs, v); break;
    case W_NO_PARENT: w.no_parent = on; break;
    case W_IGNORE_CASE: w.ignore_case = on; break;
    case W_FOLLOW_TAGS: add_list(w.follow_tags, to_lower(v)); break;
    case W_IGNORE_TAGS: add_list(w.ignore_tags, to_lower(v)); break;
    case W_RESTRICT:
        for (auto& m : split(to_lower(v), ',', false)) {
            if (m == "unix") w.r_windows = false;
            else if (m == "windows") w.r_windows = true;
            else if (m == "nocontrol") w.r_nocontrol = true;
            else if (m == "ascii") w.r_ascii = true;
            else if (m == "lowercase") w.r_lower = true;
            else if (m == "uppercase") w.r_upper = true;
            else {
                live_err(c, "wget: restrict-file-names: Invalid value '" + v + "'.\n");
                return 2;
            }
        }
        break;
    default: break;
    }
    return -1;
}

int usage_error(Cmd& c, const std::string& msg) {
    live_err(c, "wget: " + msg + "\n" + kUsage);
    return 2;
}

// GNU getopt_long as Wget calls it: options anywhere, "--" ends them, long
// names may be shortened while unique, booleans take --no-, and -n takes
// letters (-nv -nc -nd -nH -np).
int parse_args(Cmd& c, W& w, const std::vector<std::string>& args) {
    for (size_t i = 1; i < args.size(); i++) {
        const std::string& a = args[i];
        if (a == "--") {
            for (i++; i < args.size(); i++) w.urls.push_back(args[i]);
            break;
        }
        if (a.size() > 2 && a[0] == '-' && a[1] == '-') {
            std::string name = a.substr(2), val;
            bool has_val = false;
            size_t eq = name.find('=');
            if (eq != std::string::npos) {
                val = name.substr(eq + 1);
                name = name.substr(0, eq);
                has_val = true;
            }
            const Def* d = nullptr;
            bool on = true;
            for (const Def& x : kDefs)
                if (name == x.name) d = &x;
            if (!d && starts_with(name, "no-"))
                for (const Def& x : kDefs)
                    if (!x.arg && name.substr(3) == x.name) d = &x, on = false;
            if (!d) {
                std::vector<std::pair<const Def*, bool>> hits;
                std::string names;
                for (const Def& x : kDefs) {
                    if (starts_with(x.name, name)) hits.push_back({&x, true}), names += std::string(" '--") + x.name + "'";
                    if (!x.arg && starts_with(std::string("no-") + x.name, name))
                        hits.push_back({&x, false}), names += std::string(" '--no-") + x.name + "'";
                }
                bool same = !hits.empty();
                for (auto& h : hits)
                    if (h.first->id != hits[0].first->id || h.second != hits[0].second) same = false;
                if (same) {
                    d = hits[0].first;
                    on = hits[0].second;
                } else if (!hits.empty()) {
                    return usage_error(c, "option '--" + name + "' is ambiguous; possibilities:" + names);
                } else {
                    return usage_error(c, "unrecognized option '--" + name + "'");
                }
            }
            if (d->arg) {
                if (!has_val) {
                    if (i + 1 >= args.size()) return usage_error(c, std::string("option '--") + d->name + "' requires an argument");
                    val = args[++i];
                }
            } else if (has_val) {
                return usage_error(c, std::string("option '--") + (on ? "" : "no-") + d->name + "' doesn't allow an argument");
            }
            int r = apply(c, w, d->id, val, on);
            if (r >= 0) return r;
            continue;
        }
        if (a.size() > 1 && a[0] == '-') {
            for (size_t j = 1; j < a.size(); j++) {
                char ch = a[j];
                if (ch == 'n') {
                    std::string v;
                    if (j + 1 < a.size()) v = a.substr(j + 1);
                    else if (i + 1 < args.size()) v = args[++i];
                    else return usage_error(c, "option requires an argument -- 'n'");
                    for (char f : v) {
                        int id = f == 'v' ? W_NO_VERBOSE : f == 'c' ? W_NO_CLOBBER : f == 'd' ? W_NO_DIRECTORIES
                               : f == 'H' ? W_NO_HOST_DIRECTORIES : f == 'p' ? W_NO_PARENT : 0;
                        if (!id) {
                            live_err(c, std::string("wget: illegal option -- `-n") + f + "'\n" + kUsage);
                            return 1;
                        }
                        apply(c, w, id, "", true);
                    }
                    break;
                }
                const Def* d = nullptr;
                for (const Def& x : kDefs)
                    if (x.sh == ch) d = &x;
                if (!d) return usage_error(c, std::string("invalid option -- '") + ch + "'");
                if (d->arg) {
                    std::string v;
                    if (j + 1 < a.size()) v = a.substr(j + 1);
                    else if (i + 1 < args.size()) v = args[++i];
                    else return usage_error(c, std::string("option requires an argument -- '") + ch + "'");
                    int r = apply(c, w, d->id, v, true);
                    if (r >= 0) return r;
                    break;
                }
                int r = apply(c, w, d->id, "", true);
                if (r >= 0) return r;
            }
            continue;
        }
        w.urls.push_back(a);
    }
    return -1;
}

// ── URLs ──

struct Url {
    std::string scheme, user, pass, host, path = "/", query;
    int port = 0;
    bool has_user = false, has_pass = false, has_query = false, v6 = false;
    int default_port() const { return scheme == "https" ? 443 : scheme == "ftp" ? 21 : scheme == "ftps" ? 990 : 80; }
    int eff_port() const { return port ? port : default_port(); }
    std::string host_part() const { return v6 ? "[" + host + "]" : host; }
    std::string hostport() const {
        return host_part() + (port && port != default_port() ? ":" + std::to_string(port) : "");
    }
    std::string str(bool hide = false) const {
        std::string s = scheme + "://";
        if (has_user) {
            s += user;
            if (has_pass) s += ":" + (hide ? std::string("*password*") : pass);
            s += "@";
        }
        return s + hostport() + path + (has_query ? "?" + query : "");
    }
    std::string key() const { return scheme + "://" + hostport() + path + (has_query ? "?" + query : ""); }
};

int hexv(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

std::string unescape(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && hexv(s[i + 1]) >= 0 && hexv(s[i + 2]) >= 0) {
            o += (char)(hexv(s[i + 1]) * 16 + hexv(s[i + 2]));
            i += 2;
        } else {
            o += s[i];
        }
    }
    return o;
}

// Percent-encodes what a URL may not hold as it is (spaces, quotes, bytes
// above 127, a '%' that starts no escape), as Wget re-encodes URLs.
std::string reencode(const std::string& s) {
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char ch = (unsigned char)s[i];
        bool bad = ch <= 32 || ch >= 127 || strchr("\"<>\\^`{|}", ch) != nullptr;
        if (ch == '%' && !(i + 2 < s.size() && hexv(s[i + 1]) >= 0 && hexv(s[i + 2]) >= 0)) bad = true;
        if (bad) {
            o += '%';
            o += hex[ch >> 4];
            o += hex[ch & 15];
        } else {
            o += (char)ch;
        }
    }
    return o;
}

std::string remove_dots(const std::string& path) {
    std::vector<std::string> out;
    std::vector<std::string> segs = split(path, '/', true);
    bool dir = false;
    for (size_t i = 0; i < segs.size(); i++) {
        const std::string& s = segs[i];
        if (i == 0 && s.empty()) continue;
        dir = false;
        if (s == ".") {
            dir = true;
        } else if (s == "..") {
            if (!out.empty()) out.pop_back();
            dir = true;
        } else {
            out.push_back(s);
        }
    }
    std::string r;
    for (auto& s : out) r += "/" + s;
    if (r.empty() || dir) r += "/";
    return r;
}

bool scheme_of(const std::string& s, std::string& scheme) {
    size_t i = 0;
    while (i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '+' || s[i] == '-' || s[i] == '.')) i++;
    if (i == 0 || i >= s.size() || s[i] != ':' || !isalpha((unsigned char)s[0])) return false;
    scheme = to_lower(s.substr(0, i));
    return true;
}

// Parses an absolute URL; one without "scheme://" is taken as http.
// Returns false when it names no host, or a scheme other than those given.
bool parse_url(const std::string& in, Url& u, std::string* bad_scheme = nullptr) {
    std::string s = trim(in);
    size_t p = s.find("://");
    std::string sch;
    if (p == std::string::npos || !scheme_of(s.substr(0, p + 1), sch)) {
        s = "http://" + s;
        p = 4;
        sch = "http";
    }
    if (sch != "http" && sch != "https" && sch != "ftp" && sch != "ftps") {
        if (bad_scheme) *bad_scheme = in;
        return false;
    }
    u = Url();
    u.scheme = sch;
    std::string rest = s.substr(p + 3);
    size_t frag = rest.find('#');
    if (frag != std::string::npos) rest.resize(frag);
    size_t a_end = rest.find_first_of("/?");
    std::string auth = rest.substr(0, a_end), tail = a_end == std::string::npos ? "" : rest.substr(a_end);
    size_t at = auth.rfind('@');
    if (at != std::string::npos) {
        std::string ui = auth.substr(0, at);
        auth = auth.substr(at + 1);
        size_t colon = ui.find(':');
        u.has_user = true;
        u.user = ui.substr(0, colon);
        if (colon != std::string::npos) {
            u.has_pass = true;
            u.pass = ui.substr(colon + 1);
        }
    }
    std::string port;
    if (!auth.empty() && auth[0] == '[') {
        size_t e = auth.find(']');
        if (e == std::string::npos) return false;
        u.host = auth.substr(1, e - 1);
        u.v6 = true;
        if (e + 1 < auth.size() && auth[e + 1] == ':') port = auth.substr(e + 2);
    } else {
        size_t colon = auth.rfind(':');
        u.host = auth.substr(0, colon);
        if (colon != std::string::npos) port = auth.substr(colon + 1);
    }
    u.host = to_lower(u.host);
    if (u.host.empty()) return false;
    if (!port.empty()) {
        for (char ch : port)
            if (!isdigit((unsigned char)ch)) return false;
        u.port = atoi(port.c_str());
        if (u.port == u.default_port()) u.port = 0;
    }
    size_t q = tail.find('?');
    std::string path = tail.substr(0, q);
    if (q != std::string::npos) {
        u.has_query = true;
        u.query = reencode(tail.substr(q + 1));
    }
    u.path = remove_dots(reencode(path.empty() ? "/" : path));
    return true;
}

// A link's target, from the page it is on. False for links no HTTP client
// follows (mailto:, javascript:, data: and the like).
bool resolve(const Url& base, const std::string& ref_in, Url& out) {
    std::string ref;
    for (char ch : ref_in)
        if (ch != '\n' && ch != '\r' && ch != '\t') ref += ch;
    ref = trim(ref);
    std::string sch;
    if (scheme_of(ref, sch)) {
        if (sch != "http" && sch != "https" && sch != "ftp" && sch != "ftps") return false;
        if (ref.compare(sch.size(), 3, "://") == 0) return parse_url(ref, out);
        ref = ref.substr(sch.size() + 1);   // "http:page.html": relative
        if (sch != base.scheme) return false;
    }
    size_t frag = ref.find('#');
    if (frag != std::string::npos) ref.resize(frag);
    if (starts_with(ref, "//")) return parse_url(base.scheme + ":" + ref, out);
    out = base;
    out.has_user = out.has_pass = false;
    out.user.clear();
    out.pass.clear();
    if (ref.empty()) return true;
    size_t q = ref.find('?');
    std::string path = ref.substr(0, q);
    if (q != std::string::npos) {
        out.has_query = true;
        out.query = reencode(ref.substr(q + 1));
    } else {
        out.has_query = false;
        out.query.clear();
    }
    if (path.empty()) {
        if (q == std::string::npos) return true;
        return true;   // "?q": the same path, a new query
    }
    if (path[0] == '/') {
        out.path = remove_dots(reencode(path));
    } else {
        std::string dir = base.path.substr(0, base.path.rfind('/') + 1);
        out.path = remove_dots(reencode(dir + path));
    }
    return true;
}

bool numeric_host(const std::string& h) {
    if (h.find(':') != std::string::npos) return true;
    for (char ch : h)
        if (!isdigit((unsigned char)ch) && ch != '.') return false;
    return !h.empty();
}

// ── Formatting, as Wget prints numbers, rates and times ──

std::string now_str() { return format_date("%Y-%m-%d %H:%M:%S", (int64_t)time(nullptr), 0, false); }

std::string human(long long n) {
    if (n < 1024) return std::to_string(n);
    static const char units[] = "KMGTPE";
    double v = (double)n;
    int i = -1;
    while (v >= 1024 && i < 5) {
        v /= 1024;
        i++;
    }
    char b[32];
    if (v < 10) snprintf(b, sizeof b, "%.1f%c", v, units[i]);
    else snprintf(b, sizeof b, "%.0f%c", v, units[i]);
    return b;
}

void rate_parts(double bytes, double secs, double& v, int& unit, int& prec) {
    if (secs < 1e-6) secs = 1e-6;
    v = bytes / secs;
    unit = 0;
    while (v >= 1024 && unit < 4) {
        v /= 1024;
        unit++;
    }
    prec = v >= 99.95 ? 0 : v >= 9.995 ? 1 : 2;
}

std::string rate(double bytes, double secs) {
    static const char* names[] = {"B/s", "KB/s", "MB/s", "GB/s", "TB/s"};
    double v;
    int u, p;
    rate_parts(bytes, secs, v, u, p);
    char b[48];
    snprintf(b, sizeof b, "%.*f %s", p, v, names[u]);
    return b;
}

std::string short_rate(double bytes, double secs) {
    static const char names[] = "BKMGT";
    double v;
    int u, p;
    rate_parts(bytes, secs, v, u, p);
    char b[48];
    snprintf(b, sizeof b, "%4.*f%c", p, v, names[u]);
    return b;
}

std::string secs_str(double t) {
    char b[48];
    if (t < 0.0005) return "0s";
    if (t < 0.01) snprintf(b, sizeof b, "%.3fs", t);
    else if (t < 0.1) snprintf(b, sizeof b, "%.2fs", t);
    else if (t < 10) snprintf(b, sizeof b, "%.1fs", t);
    else if (t < 60) snprintf(b, sizeof b, "%ds", (int)t);
    else if (t < 3600) snprintf(b, sizeof b, "%dm %ds", (int)t / 60, (int)t % 60);
    else snprintf(b, sizeof b, "%dh %dm %ds", (int)t / 3600, (int)t / 60 % 60, (int)t % 60);
    return b;
}

std::string eta_str(long long secs) {
    char b[48];
    if (secs < 100) snprintf(b, sizeof b, "%llds", secs);
    else if (secs < 100 * 60) snprintf(b, sizeof b, "%lldm %llds", secs / 60, secs % 60);
    else if (secs < 48 * 3600) snprintf(b, sizeof b, "%lldh %lldm", secs / 3600, secs / 60 % 60);
    else if (secs < 100LL * 86400) snprintf(b, sizeof b, "%lldd %lldh", secs / 86400, secs / 3600 % 24);
    else snprintf(b, sizeof b, "%lldd", secs / 86400);
    return b;
}

double since(int64_t us) { return (double)(now_us() - us) / 1e6; }

// ── The log ──

enum Lv { L_VERBOSE, L_NONVERBOSE, L_NOTQUIET, L_PROGRESS };

struct Log {
    Cmd* c = nullptr;
    int verbosity = 2;
    bool show_progress = false;
    FILE* f = nullptr;
    bool shown(Lv lv) const {
        switch (lv) {
        case L_VERBOSE: return verbosity >= 2;
        case L_NONVERBOSE: return verbosity == 1;
        case L_NOTQUIET: return verbosity >= 1;
        case L_PROGRESS: return verbosity >= 2 || show_progress;
        }
        return false;
    }
    void put(Lv lv, const std::string& s) {
        if (s.empty() || !shown(lv)) return;
        if (f) {
            fwrite(s.data(), 1, s.size(), f);
            fflush(f);
        } else {
            live_err(*c, s);
        }
    }
};

// ── Progress: Wget's dots, or its bar at a terminal ──

struct Progress {
    Log* log = nullptr;
    bool bar = false, active = false;
    int dot_bytes = 1024, dots_in_line = 50, spacing = 10;
    long long initial = 0, total = -1, got = 0;   // total: the whole file; got: bytes this time
    int dots = 0;
    long long rows = 0, accum = 0;
    int64_t start = 0, row_start = 0, last_draw = 0;
    long long row_bytes = 0;
    std::string name;
    int cols = 80;

    void style(const std::string& s) {
        if (s == "binary") dot_bytes = 8192, spacing = 16, dots_in_line = 48;
        else if (s == "mega") dot_bytes = 65536, spacing = 8, dots_in_line = 48;
        else if (s == "giga") dot_bytes = 1 << 20, spacing = 8, dots_in_line = 32;
    }
    void row_head() {
        char b[32];
        snprintf(b, sizeof b, "\n%6lldK", rows * dot_bytes * dots_in_line / 1024);
        log->put(L_PROGRESS, b);
    }
    void create(const std::string& n, long long init, long long tot) {
        name = n;
        initial = init;
        total = tot;
        got = 0;
        dots = 0;
        rows = 0;
        accum = 0;
        active = true;
        start = row_start = now_us();
        last_draw = 0;
        row_bytes = 0;
        if (bar) {
            draw(false);
            return;
        }
        if (initial > 0) {
            long long row = (long long)dot_bytes * dots_in_line;
            long long rem = initial % row, skipped = initial - rem;
            rows = skipped / row;
            if (skipped) {
                std::string k = std::to_string(skipped / 1024);
                int w = std::max(6, (int)k.size());
                log->put(L_PROGRESS, "\n" + std::string(2 + w, ' ') + "[ skipping " + k + "K ]");
            }
            row_head();
            std::string commas;
            for (; rem >= dot_bytes; rem -= dot_bytes) {
                if (dots % spacing == 0) commas += ' ';
                commas += ',';
                dots++;
            }
            log->put(L_PROGRESS, commas);
            accum = rem;
        }
    }
    std::string pct(long long have) const {
        if (total <= 0) return "";
        char b[16];
        snprintf(b, sizeof b, "%3d%%", (int)std::min<long long>(100, have * 100 / total));
        return b;
    }
    void update(long long n) {
        if (!active) return;
        got += n;
        row_bytes += n;
        if (bar) {
            if (now_us() - last_draw > 200000) draw(false);
            return;
        }
        accum += n;
        std::string s;
        while (accum >= dot_bytes) {
            accum -= dot_bytes;
            if (dots == 0) {
                log->put(L_PROGRESS, s);
                s.clear();
                row_head();
            }
            if (dots % spacing == 0) s += ' ';
            s += '.';
            dots++;
            if (dots >= dots_in_line) {
                rows++;
                long long have = rows * dot_bytes * dots_in_line;
                s += pct(have);
                double secs = since(row_start);
                s += " " + short_rate((double)row_bytes, secs);
                if (total > 0) {
                    double speed = (double)got / std::max(1e-6, since(start));
                    s += " " + eta_str((long long)((double)(total - initial - got) / std::max(1.0, speed)));
                }
                dots = 0;
                row_start = now_us();
                row_bytes = 0;
            }
        }
        log->put(L_PROGRESS, s);
    }
    void finish() {
        if (!active) return;
        active = false;
        if (bar) {
            draw(true);
            return;
        }
        if (dots == 0) row_head();
        std::string s;
        for (int i = dots; i < dots_in_line; i++) {
            if (i % spacing == 0) s += ' ';
            s += ' ';
        }
        s += pct(initial + got);
        s += " " + short_rate((double)row_bytes, since(row_start)) + "=" + secs_str(since(start));
        log->put(L_PROGRESS, s + "\n\n");
    }
    void draw(bool done) {
        last_draw = now_us();
        long long have = initial + got;
        int width = std::max(40, cols - 1);
        std::string nm = name.size() > 20 ? name.substr(name.size() - 20) : name;
        nm.resize(20, ' ');
        std::string size = human(have);
        double secs = since(start);
        std::string speed = got > 0 ? rate((double)got, secs) : "--.-KB/s";
        std::string tail;
        if (done) tail = "in " + secs_str(secs);
        else if (total > 0 && got > 0)
            tail = "eta " + eta_str((long long)((double)(total - have) / std::max(1.0, (double)got / std::max(1e-6, secs))));
        char right[96];
        snprintf(right, sizeof right, " %8s  %9s    %-10s", size.c_str(), speed.c_str(), tail.c_str());
        int barw = width - 20 - 4 - 2 - (int)strlen(right);
        if (barw < 5) barw = 5;
        std::string b(barw, ' ');
        std::string p = "    ";
        if (total > 0) {
            int fill = (int)(std::min<long long>(have, total) * barw / total);
            for (int i = 0; i < fill; i++) b[i] = '=';
            if (fill < barw) b[fill] = '>';
            else b[barw - 1] = '>';
            p = pct(have);
        } else {
            int pos = (int)((now_us() / 100000) % (barw > 3 ? barw - 2 : 1));
            if (done) pos = 0;
            for (int i = 0; i < 3 && pos + i < barw; i++) b[pos + i] = "<=>"[i];
        }
        log->put(L_PROGRESS, "\r" + nm + p + "[" + b + "]" + right + (done ? "\n\n" : ""));
    }
};

// ── robots.txt ──

struct Robots {
    std::vector<std::pair<bool, std::string>> rules;   // allow?, path prefix
    bool allows(const std::string& path) const {
        std::string p = unescape(path);
        for (auto& r : rules)
            if (starts_with(p, r.second)) return r.first;
        return true;
    }
};

Robots parse_robots(const std::string& text) {
    // The records for "wget" if there are any, else those for "*".
    std::vector<std::pair<bool, std::string>> mine, star;
    bool in_mine = false, in_star = false, agents_open = false;
    for (std::string line : split_lines(text)) {
        size_t hash = line.find('#');
        if (hash != std::string::npos) line.resize(hash);
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = to_lower(trim(line.substr(0, colon))), val = trim(line.substr(colon + 1));
        if (key == "user-agent") {
            if (!agents_open) in_mine = in_star = false;
            agents_open = true;
            std::string a = to_lower(val);
            if (a == "*") in_star = true;
            else if (a.find("wget") != std::string::npos) in_mine = true;
            continue;
        }
        agents_open = false;
        if (key != "disallow" && key != "allow") continue;
        bool allow = key == "allow";
        if (val.empty()) {
            if (!allow) val = "";
            else continue;
            // "Disallow:" with nothing: everything is allowed.
            continue;
        }
        if (in_mine) mine.push_back({allow, unescape(val)});
        if (in_star) star.push_back({allow, unescape(val)});
    }
    Robots r;
    r.rules = !mine.empty() ? mine : star;
    return r;
}

// ── Links in HTML and CSS ──

struct Link {
    std::string raw;   // as written (entities not decoded)
    size_t pos = 0, len = 0;
    bool inline_ = false;   // a page requisite (an image, a style sheet …)
    bool html = false;      // expected to be a page (a, frame, iframe)
};

size_t ifind(const std::string& s, const std::string& what, size_t from) {
    for (size_t i = from; i + what.size() <= s.size(); i++)
        if (strncasecmp(s.c_str() + i, what.c_str(), what.size()) == 0) return i;
    return std::string::npos;
}

void css_links(const std::string& s, size_t off, size_t end, std::vector<Link>& out) {
    size_t i = off;
    while (i < end) {
        if (s.compare(i, 2, "/*") == 0) {
            size_t e = s.find("*/", i + 2);
            i = e == std::string::npos || e >= end ? end : e + 2;
            continue;
        }
        bool url = i + 4 <= end && strncasecmp(s.c_str() + i, "url(", 4) == 0;
        bool imp = !url && i + 7 <= end && strncasecmp(s.c_str() + i, "@import", 7) == 0;
        if (!url && !imp) {
            i++;
            continue;
        }
        size_t j = i + (url ? 4 : 7);
        while (j < end && isspace((unsigned char)s[j])) j++;
        if (imp && j + 4 <= end && strncasecmp(s.c_str() + j, "url(", 4) == 0) {
            i = j;
            continue;
        }
        char q = j < end && (s[j] == '"' || s[j] == '\'') ? s[j] : 0;
        if (imp && !q) {
            i = j;
            continue;
        }
        if (q) j++;
        size_t vs = j;
        while (j < end && (q ? s[j] != q : (s[j] != ')' && !isspace((unsigned char)s[j])))) j++;
        size_t ve = j;
        if (!q)
            while (ve > vs && isspace((unsigned char)s[ve - 1])) ve--;
        if (ve > vs) {
            Link l;
            l.raw = s.substr(vs, ve - vs);
            l.pos = vs;
            l.len = ve - vs;
            l.inline_ = true;
            out.push_back(l);
        }
        i = j + 1;
    }
}

struct Attr {
    std::string name, value;
    size_t pos = 0, len = 0;
};

// What an attribute of a tag links to: 0 nothing, 1 a page, 2 a requisite,
// 3 a requisite that is a page (frames).
int link_kind(const std::string& tag, const std::string& attr) {
    static const struct {
        const char* tag;
        const char* attr;
        int kind;
    } kTable[] = {
        {"a", "href", 1}, {"area", "href", 1}, {"applet", "code", 2}, {"bgsound", "src", 2}, {"body", "background", 2},
        {"embed", "href", 1}, {"embed", "src", 2}, {"fig", "src", 2}, {"frame", "src", 3}, {"iframe", "src", 3},
        {"img", "href", 2}, {"img", "lowsrc", 2}, {"img", "src", 2}, {"input", "src", 2}, {"layer", "src", 3},
        {"object", "data", 2}, {"overlay", "src", 3}, {"script", "src", 2}, {"table", "background", 2},
        {"td", "background", 2}, {"th", "background", 2}, {"source", "src", 2}, {"video", "poster", 2},
        {"video", "src", 2}, {"audio", "src", 2}, {"track", "src", 2},
    };
    for (auto& e : kTable)
        if (tag == e.tag && attr == e.attr) return e.kind;
    return 0;
}

void html_links(const std::string& s, const W& w, std::vector<Link>& out, std::string& base_href) {
    size_t i = 0;
    auto wanted = [&](const std::string& tag) {
        if (!w.follow_tags.empty() && std::find(w.follow_tags.begin(), w.follow_tags.end(), tag) == w.follow_tags.end())
            return false;
        return std::find(w.ignore_tags.begin(), w.ignore_tags.end(), tag) == w.ignore_tags.end();
    };
    while ((i = s.find('<', i)) != std::string::npos) {
        if (s.compare(i, 4, "<!--") == 0) {
            size_t e = s.find("-->", i + 4);
            i = e == std::string::npos ? s.size() : e + 3;
            continue;
        }
        size_t j = i + 1;
        size_t ns = j;
        while (j < s.size() && (isalnum((unsigned char)s[j]) || s[j] == '-' || s[j] == ':')) j++;
        if (j == ns) {
            i = j;
            continue;
        }
        std::string tag = to_lower(s.substr(ns, j - ns));
        std::vector<Attr> attrs;
        while (j < s.size() && s[j] != '>') {
            while (j < s.size() && (isspace((unsigned char)s[j]) || s[j] == '/')) j++;
            if (j >= s.size() || s[j] == '>') break;
            size_t an = j;
            while (j < s.size() && !isspace((unsigned char)s[j]) && s[j] != '=' && s[j] != '>' && s[j] != '/') j++;
            Attr a;
            a.name = to_lower(s.substr(an, j - an));
            if (j == an) {
                j++;
                continue;
            }
            size_t k = j;
            while (k < s.size() && isspace((unsigned char)s[k])) k++;
            if (k < s.size() && s[k] == '=') {
                k++;
                while (k < s.size() && isspace((unsigned char)s[k])) k++;
                if (k < s.size() && (s[k] == '"' || s[k] == '\'')) {
                    char q = s[k];
                    size_t e = s.find(q, k + 1);
                    if (e == std::string::npos) e = s.size();
                    a.pos = k + 1;
                    a.len = e - k - 1;
                    j = e + 1;
                } else {
                    size_t e = k;
                    while (e < s.size() && !isspace((unsigned char)s[e]) && s[e] != '>') e++;
                    a.pos = k;
                    a.len = e - k;
                    j = e;
                }
                a.value = s.substr(a.pos, a.len);
            }
            attrs.push_back(a);
        }
        size_t after = j < s.size() ? j + 1 : s.size();
        i = after;
        auto get = [&](const char* n) -> const Attr* {
            for (auto& a : attrs)
                if (a.name == n) return &a;
            return nullptr;
        };
        if (tag == "base") {
            if (const Attr* h = get("href")) base_href = html_unescape(h->value);
        } else if (wanted(tag)) {
            if (tag == "link") {
                if (const Attr* h = get("href")) {
                    const Attr* rel = get("rel");
                    std::string r = rel ? to_lower(rel->value) : "";
                    Link l;
                    l.raw = h->value;
                    l.pos = h->pos;
                    l.len = h->len;
                    l.inline_ = r.find("stylesheet") != std::string::npos || r.find("icon") != std::string::npos ||
                                r.find("preload") != std::string::npos || r.find("manifest") != std::string::npos;
                    l.html = !l.inline_;
                    if (!l.raw.empty()) out.push_back(l);
                }
            } else if (tag == "meta") {
                const Attr* he = get("http-equiv");
                const Attr* ct = get("content");
                if (he && ct && to_lower(he->value) == "refresh") {
                    size_t u = ifind(ct->value, "url=", 0);
                    if (u != std::string::npos) {
                        size_t vs = u + 4, ve = ct->value.size();
                        while (vs < ve && (ct->value[vs] == '\'' || ct->value[vs] == '"' || isspace((unsigned char)ct->value[vs]))) vs++;
                        while (ve > vs && (ct->value[ve - 1] == '\'' || ct->value[ve - 1] == '"' || isspace((unsigned char)ct->value[ve - 1]))) ve--;
                        Link l;
                        l.raw = ct->value.substr(vs, ve - vs);
                        l.pos = ct->pos + vs;
                        l.len = ve - vs;
                        l.html = true;
                        if (!l.raw.empty()) out.push_back(l);
                    }
                }
            }
            for (auto& a : attrs) {
                if (a.name == "srcset" && (tag == "img" || tag == "source")) {
                    // "a.png 1x, b.png 2x"
                    size_t k = 0;
                    while (k < a.value.size()) {
                        while (k < a.value.size() && (isspace((unsigned char)a.value[k]) || a.value[k] == ',')) k++;
                        size_t us = k;
                        while (k < a.value.size() && !isspace((unsigned char)a.value[k])) k++;
                        size_t ue = k;
                        if (ue > us && a.value[ue - 1] == ',') ue--;
                        if (ue > us) {
                            Link l;
                            l.raw = a.value.substr(us, ue - us);
                            l.pos = a.pos + us;
                            l.len = ue - us;
                            l.inline_ = true;
                            out.push_back(l);
                        }
                        while (k < a.value.size() && a.value[k] != ',') k++;
                    }
                    continue;
                }
                if (a.name == "style") {
                    css_links(s, a.pos, a.pos + a.len, out);
                    continue;
                }
                int kind = link_kind(tag, a.name);
                if (!kind || a.value.empty()) continue;
                Link l;
                l.raw = a.value;
                l.pos = a.pos;
                l.len = a.len;
                l.inline_ = kind >= 2;
                l.html = kind == 1 || kind == 3;
                out.push_back(l);
            }
        }
        if (tag == "script" || tag == "style") {
            size_t e = ifind(s, "</" + tag, after);
            if (e == std::string::npos) e = s.size();
            if (tag == "style" && wanted("style")) css_links(s, after, e, out);
            i = e;
        }
    }
}

bool is_html_type(const std::string& t) { return t == "text/html" || t == "application/xhtml+xml"; }

bool html_suffix(const std::string& name) {
    std::string l = to_lower(name);
    return ends_with(l, ".html") || ends_with(l, ".htm");
}

// ── The downloader ──

enum Act { A_NONE, A_SAVE, A_REDIRECT, A_ERROR, A_AUTH_RETRY, A_AUTH_FAIL, A_NOT_MODIFIED, A_FULL, A_SPIDER_OK, A_WRITE_FAIL };

struct Got {
    int code = 0;
    bool ok = false;          // there is a document (downloaded, or kept from before)
    std::string local;        // its file ("" when it went to stdout)
    std::string final_url;
    std::string ctype;
    bool tmp = false;         // downloaded only for its links: removed after
    std::string body;         // kept for stdout and for robots.txt
    bool have_body = false;
    bool fatal = false;       // stop everything (cancelled, quota)
};

class Wget;

struct Req {
    Wget* g = nullptr;
    Url url;
    std::string orig_local;   // the name from the URL
    bool tmp = false, want_body = false, spider_head = false, recursive_ctx = false;
    int attempt = 1;
    // Response.
    int status = 0;
    std::string reason, ip;
    bool http10 = false, announced = false, auth_tried = false, any_headers = false;
    int auth = 0;            // 0 none, 1 Basic (our header), 2 libcurl's (Digest, NTLM …)
    int lib_401s = 0;
    std::vector<std::pair<std::string, std::string>> hdrs;
    Act act = A_NONE;
    bool err_body = false;
    // Body.
    FILE* f = nullptr;
    bool to_stdout = false, own_file = false;
    std::string local;
    long long restval = 0, got = 0, total = -1, clen = -1;
    std::string ctype, location, disposition;
    int64_t last_mod = -1, ims = -1;
    int64_t t0 = 0;
    std::string body;
    bool write_failed = false;
    int write_errno = 0;
    Progress prog;
    std::string hdr(const std::string& name) const {
        for (auto it = hdrs.rbegin(); it != hdrs.rend(); ++it)
            if (to_lower(it->first) == name) return it->second;
        return "";
    }
    bool keepalive() const {
        std::string conn = to_lower(hdr("connection"));
        if (http10) return conn.find("keep-alive") != std::string::npos;
        return conn.find("close") == std::string::npos;
    }
};

size_t on_header(char* p, size_t sz, size_t n, void* u);
size_t on_body(char* p, size_t sz, size_t n, void* u);
int on_xfer(void* u, curl_off_t, curl_off_t, curl_off_t, curl_off_t);

class Wget {
   public:
    Cmd& c;
    W& w;
    Log log;
    CURL* h = nullptr;
    int final_code = 0;
    long long total_bytes = 0;
    int total_files = 0;
    double total_secs = 0;
    FILE* out_doc = nullptr;
    bool out_stdout = false;
    std::string out_doc_path;
    std::string conn_key;   // host:port of the connection kept alive
    bool conn_open = false;
    bool cookies_loaded = false;
    bool cancelled = false, quota_hit = false;
    std::map<std::string, std::string> downloaded;   // URL key → local file
    struct Doc {
        std::string local;
        Url url;
        bool css = false;
    };
    std::vector<Doc> docs;   // for -k
    std::map<std::string, Robots> robots;
    std::string ua;
    // The proxy for a URL ("" for none).
    std::string proxy_for(const Url& u) const {
        if (!w.use_proxy) return "";
        auto env = [&](const char* name) {
            std::string v = c.sh->get(name);
            if (v.empty()) {
                std::string up = name;
                for (char& ch : up) ch = (char)toupper((unsigned char)ch);
                v = c.sh->get(up);
            }
            return v;
        };
        std::string p = u.scheme == "https" ? (w.proxy_set ? w.https_proxy : env("https_proxy"))
                                            : (w.proxy_set ? w.http_proxy : env("http_proxy"));
        if (p.empty()) return "";
        std::string np = !w.no_proxy.empty() ? w.no_proxy : env("no_proxy");
        for (auto d : split(np, ',', false)) {
            d = to_lower(trim(d));
            if (d.empty()) continue;
            if (d == "*") return "";
            if (d[0] == '.') d = d.substr(1);
            if (u.host == d || ends_with(u.host, "." + d)) return "";
        }
        return p;
    }

    Wget(Cmd& cc, W& ww) : c(cc), w(ww) {
        log.c = &c;
        log.verbosity = w.verbosity;
        log.show_progress = w.show_progress;
        ua = w.has_ua ? w.ua : std::string("Wget/1.21.4 (OpenCodeNX nxsh)");
    }
    ~Wget() {
        if (h) curl_easy_cleanup(h);
        if (out_doc) fclose(out_doc);
        if (log.f) fclose(log.f);
    }

    void note(int code) {
        if (code == 0) return;
        if (final_code == 0 || (code != 1 && (final_code == 1 || code < final_code))) final_code = code;
    }

    bool dirstruct() const {
        if (w.no_dirs) return false;
        return w.force_dirs || w.recursive || w.page_requisites;
    }
    bool allow_clobber() const {
        return w.no_clobber || w.cont || w.timestamping || dirstruct() || w.has_output_doc || w.backups > 0;
    }

    // A file name part made safe: escapes decoded, then what the OS's file
    // names (--restrict-file-names) hold not escaped again.
    std::string restrict_part(const std::string& s) const {
        std::string d = unescape(s), o;
        static const char* hex = "0123456789ABCDEF";
        for (unsigned char ch : d) {
            bool esc = ch == '/' || ch == 0;
            if (!w.r_nocontrol && (ch < 32 || ch == 127 || (ch >= 128 && ch < 160))) esc = true;
            if (w.r_windows && strchr("\\|:?\"*<>", ch)) esc = true;
            if (w.r_ascii && ch >= 128) esc = true;
            if (esc) {
                o += '%';
                o += hex[ch >> 4];
                o += hex[ch & 15];
            } else {
                char x = (char)ch;
                if (w.r_lower) x = (char)tolower(ch);
                if (w.r_upper) x = (char)toupper(ch);
                o += x;
            }
        }
        return o;
    }

    // The file a URL is saved as (before -E, --content-disposition and .1).
    std::string local_name(const Url& u) const {
        std::vector<std::string> parts;
        if (!w.prefix.empty()) parts.push_back(w.prefix);
        std::vector<std::string> segs = split(u.path.substr(1), '/', true);
        std::string file = segs.empty() ? "" : segs.back();
        if (!segs.empty()) segs.pop_back();
        if (dirstruct()) {
            if (w.proto_dirs) parts.push_back(u.scheme);
            if (!w.no_host_dirs) {
                std::string hp = u.host_part();
                if (u.port && u.port != u.default_port()) hp += (w.r_windows ? "+" : ":") + std::to_string(u.port);
                parts.push_back(hp);
            }
            for (size_t i = (size_t)std::max(0, w.cut_dirs); i < segs.size(); i++)
                if (!segs[i].empty()) parts.push_back(restrict_part(segs[i]));
        }
        std::string name = file.empty() ? w.default_page : restrict_part(file);
        if (u.has_query) name += std::string(w.r_windows ? "@" : "?") + restrict_part(u.query);
        parts.push_back(name);
        std::string rel = join(parts, "/");
        return c.path(rel);
    }

    std::string shown_name(const std::string& vpath) const {
        // The name as the user gave it: relative to the current folder.
        std::string cwd = c.sh->cwd;
        if (cwd != "/" && starts_with(vpath, cwd + "/")) return vpath.substr(cwd.size() + 1);
        if (cwd == "/" && starts_with(vpath, "/")) return vpath.substr(1);
        return vpath;
    }

    bool match_list(const std::vector<std::string>& list, const std::string& name) const {
        for (auto& p : list) {
            if (has_glob_chars(p)) {
                if (fnmatch_case(p, name, w.ignore_case)) return true;
            } else {
                std::string a = w.ignore_case ? to_lower(name) : name, b = w.ignore_case ? to_lower(p) : p;
                if (ends_with(a, b)) return true;
            }
        }
        return false;
    }
    bool acceptable(const std::string& name) const {
        if (!w.accept.empty() && !match_list(w.accept, name)) return false;
        if (!w.reject.empty() && match_list(w.reject, name)) return false;
        return true;
    }

    std::string unique(const std::string& p) const {
        for (int i = 1;; i++) {
            std::string q = p + "." + std::to_string(i);
            if (!vfs::exists(q)) return q;
        }
    }

    // ── One request ──

    void connect_line(Req& r, const std::string& proxy) {
        const Url& u = r.url;
        std::string key;
        Url pu;
        if (!proxy.empty() && parse_url(proxy, pu)) key = pu.host + ":" + std::to_string(pu.eff_port());
        else key = u.host_part() + ":" + std::to_string(u.eff_port());
        if (conn_open && conn_key == key) {
            log.put(L_VERBOSE, "Reusing existing connection to " + key + ".\n");
            r.announced = true;
            log.put(L_VERBOSE, std::string(!proxy.empty() && u.scheme == "http" ? "Proxy" : "HTTP") +
                                   " request sent, awaiting response... ");
        } else {
            conn_key = key;
            const std::string& host = proxy.empty() ? u.host : pu.host;
            int port = proxy.empty() ? u.eff_port() : pu.eff_port();
            if (numeric_host(host)) log.put(L_VERBOSE, "Connecting to " + key + "... ");
            else log.put(L_VERBOSE, "Connecting to " + host + " (" + host + ")|" + r.ip + "|:" + std::to_string(port) + "... ");
        }
        conn_open = false;
    }

    // Resolves a name as Wget shows it ("Resolving host (host)... a, b").
    bool resolve_host(const std::string& host, int port, std::string& first, curl_slist** pins) {
        if (numeric_host(host)) {
            first = host;
            return true;
        }
        log.put(L_VERBOSE, "Resolving " + host + " (" + host + ")... ");
        struct addrinfo hints;
        memset(&hints, 0, sizeof hints);
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        struct addrinfo* res = nullptr;
        int e = getaddrinfo(host.c_str(), nullptr, &hints, &res);
        if (e != 0 || !res) {
            log.put(L_VERBOSE, std::string("failed: ") + gai_strerror(e) + ".\n");
            log.put(L_NOTQUIET, "wget: unable to resolve host address '" + host + "'\n");
            if (res) freeaddrinfo(res);
            return false;
        }
        std::vector<std::string> addrs;
        for (struct addrinfo* a = res; a; a = a->ai_next) {
            char b[NI_MAXHOST];
            if (getnameinfo(a->ai_addr, a->ai_addrlen, b, sizeof b, nullptr, 0, NI_NUMERICHOST) != 0) continue;
            if (std::find(addrs.begin(), addrs.end(), b) == addrs.end()) addrs.push_back(b);
        }
        freeaddrinfo(res);
        log.put(L_VERBOSE, join(addrs, ", ") + "\n");
        if (addrs.empty()) return false;
        first = addrs[0];
        std::string pin = host + ":" + std::to_string(port) + ":";
        for (size_t i = 0; i < addrs.size(); i++) {
            if (i) pin += ",";
            pin += addrs[i].find(':') != std::string::npos ? "[" + addrs[i] + "]" : addrs[i];
        }
        *pins = curl_slist_append(*pins, pin.c_str());
        return true;
    }

    std::string date_line(const Req& r, const Url& u) const {
        std::string s = "--" + now_str() + "--  ";
        if (r.attempt > 1) {
            char b[24];
            snprintf(b, sizeof b, "(try:%2d)  ", r.attempt);
            s += b;
        }
        return s + u.str(true) + "\n";
    }

    std::string length_line(const Req& r) const {
        std::string s = "Length: ";
        if (w.ignore_length) s += "ignored";
        else if (r.clen < 0) s += "unspecified";
        else if (r.status == 206 && r.restval > 0) {
            long long tot = r.total >= 0 ? r.total : r.restval + r.clen;
            s += std::to_string(tot) + (tot >= 1024 ? " (" + human(tot) + ")" : "") + ", " + std::to_string(r.clen) +
                 (r.clen >= 1024 ? " (" + human(r.clen) + ")" : "") + " remaining";
        } else {
            s += std::to_string(r.clen) + (r.clen >= 1024 ? " (" + human(r.clen) + ")" : "");
        }
        if (!r.ctype.empty()) s += " [" + r.ctype + "]";
        return s + "\n";
    }

    // Called when a response's headers are complete. False aborts the
    // transfer (its body is not wanted).
    bool headers_done(Req& r) {
        if (r.status / 100 == 1) return true;
        if (r.status == 401 && r.auth == 2 && r.lib_401s++ == 0) return true;   // libcurl answers the challenge itself
        if (!w.server_response) log.put(L_VERBOSE, std::to_string(r.status) + " " + r.reason + "\n");
        if (!w.ignore_length) {
            std::string cl = r.hdr("content-length");
            r.clen = cl.empty() ? -1 : atoll(cl.c_str());
        }
        r.ctype = r.hdr("content-type");
        size_t semi = r.ctype.find(';');
        if (semi != std::string::npos) r.ctype.resize(semi);
        r.ctype = to_lower(trim(r.ctype));
        r.location = r.hdr("location");
        std::string lm = r.hdr("last-modified");
        r.last_mod = lm.empty() ? -1 : (int64_t)curl_getdate(lm.c_str(), nullptr);
        std::string cd = r.hdr("content-disposition");
        size_t fn = ifind(cd, "filename=", 0);
        if (fn != std::string::npos) {
            std::string v = trim(cd.substr(fn + 9));
            if (!v.empty() && v[0] == '"') {
                size_t e = v.find('"', 1);
                v = v.substr(1, e == std::string::npos ? std::string::npos : e - 1);
            } else {
                v = v.substr(0, v.find(';'));
            }
            v = vfs::basename(replace_all(v, "\\", "/"));
            if (v != "." && v != "..") r.disposition = v;
        }
        if (r.status == 401) {
            bool creds = !cred_user(r.url).empty();
            if (creds && r.auth == 0 && !r.hdr("www-authenticate").empty()) {
                r.act = A_AUTH_RETRY;
                log.put(L_VERBOSE, "Authentication selected: " + r.hdr("www-authenticate") + "\n");
                return true;
            }
            r.act = A_AUTH_FAIL;
            return true;
        }
        if ((r.status == 301 || r.status == 302 || r.status == 303 || r.status == 307 || r.status == 308) && !r.location.empty()) {
            r.act = A_REDIRECT;
            log.put(L_VERBOSE, "Location: " + r.location + " [following]\n");
            return true;
        }
        if (r.status == 304 && r.ims >= 0) {
            r.act = A_NOT_MODIFIED;
            return true;
        }
        if (r.status == 416 && r.restval > 0) {
            r.act = A_FULL;
            return false;
        }
        if (r.status / 100 == 2) {
            if (r.restval > 0 && r.status != 206) {
                if (r.clen >= 0 && r.restval >= r.clen) {
                    r.act = A_FULL;
                    return false;
                }
                r.restval = 0;
            }
            if (r.status == 206) {
                std::string cr = r.hdr("content-range");
                size_t slash = cr.find('/');
                if (slash != std::string::npos && cr.compare(slash + 1, 1, "*") != 0) r.total = atoll(cr.c_str() + slash + 1);
                else if (r.clen >= 0) r.total = r.restval + r.clen;
            } else {
                r.total = r.clen;
            }
            if (w.timestamping && r.last_mod < 0) log.put(L_NOTQUIET, "Last-modified header missing -- time-stamps turned off.\n");
            if (r.spider_head) {
                r.act = A_SPIDER_OK;
                log.put(L_VERBOSE, length_line(r));
                return true;
            }
            r.act = A_SAVE;
            return open_output(r);
        }
        r.act = A_ERROR;
        if (w.content_on_error && !r.spider_head) {
            r.err_body = true;
            r.total = r.clen;
            return open_output(r);
        }
        return true;
    }

    bool open_output(Req& r) {
        std::string name;
        if (w.has_output_doc) {
            r.to_stdout = out_stdout;
            r.f = out_doc;
            name = out_doc_path;
        } else {
            name = r.orig_local;
            if (w.content_disposition && !r.disposition.empty()) name = vfs::join(vfs::dirname(name), r.disposition);
            if (w.adjust_ext && r.status / 100 == 2) {
                if (is_html_type(r.ctype) && !html_suffix(name)) name += ".html";
                else if (r.ctype == "text/css" && !ends_with(to_lower(name), ".css")) name += ".css";
            }
            if (r.tmp) name += ".tmp";
            if (r.restval == 0 && vfs::exists(name) && (!allow_clobber() || vfs::is_dir(name))) name = unique(name);
        }
        r.local = name;
        if (!r.err_body) log.put(L_VERBOSE, length_line(r));
        log.put(L_VERBOSE, "Saving to: '" + (r.to_stdout ? std::string("STDOUT") : shown_name(name)) + "'\n");
        if (!w.has_output_doc) {
            vfs::mkdirs(vfs::dirname(name));
            c.before_write(name);
            r.f = fopen(vfs::real(name).c_str(), r.restval > 0 ? "ab" : "wb");
            if (!r.f) {
                r.write_errno = errno;
                log.put(L_NOTQUIET, "Cannot write to '" + shown_name(name) + "' (" + strerror(errno) + ").\n");
                r.act = A_WRITE_FAIL;
                return false;
            }
            r.own_file = true;
        }
        r.prog.log = &log;
        r.prog.bar = use_bar();
        if (c.sh->opt.tty) r.prog.cols = c.sh->opt.tty->cols();
        std::string st = w.progress.substr(0, w.progress.find(':'));
        if (st == "dot" && w.progress.size() > 4) r.prog.style(w.progress.substr(4));
        r.prog.create(r.to_stdout ? std::string("-") : vfs::basename(name), r.restval, r.total);
        r.t0 = now_us();
        return true;
    }

    bool use_bar() const {
        if (log.f) return false;
        std::string st = w.progress.substr(0, w.progress.find(':'));
        if (st == "dot") return false;
        if (st == "bar") return true;
        if (w.show_progress && w.verbosity < 2) return true;
        return c.sh->opt.tty && !c.sh->err_sink && c.sh->err_fd.kind == 1;
    }

    std::string cred_user(const Url& u) const {
        if (!w.http_user.empty()) return w.http_user;
        if (!w.user.empty()) return w.user;
        return u.has_user ? unescape(u.user) : "";
    }
    std::string cred_pass(const Url& u) const {
        if (w.has_http_password) return w.http_password;
        if (w.has_password) return w.password;
        return u.has_pass ? unescape(u.pass) : "";
    }

    // One HTTP exchange (libcurl does the auth's second round itself).
    CURLcode perform(Req& r, const std::string& method, const std::string& body, const std::string& referer) {
        if (!h) h = curl_easy_init();
        curl_easy_reset(h);
        const Url& u = r.url;
        std::string proxy = proxy_for(u);
        curl_slist* pins = nullptr;
        std::string ip;
        if (proxy.empty()) {
            if (!(conn_open && conn_key == u.host_part() + ":" + std::to_string(u.eff_port()))) {
                if (!resolve_host(u.host, u.eff_port(), ip, &pins)) {
                    conn_open = false;
                    return CURLE_COULDNT_RESOLVE_HOST;
                }
            }
        }
        r.ip = ip;
        connect_line(r, proxy);
        std::string url = u.scheme + "://" + u.hostport() + u.path + (u.has_query ? "?" + u.query : "");
        curl_easy_setopt(h, CURLOPT_URL, url.c_str());
#if LIBCURL_VERSION_NUM >= 0x075500
        curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http,https,ftp,ftps");
#else
        curl_easy_setopt(h, CURLOPT_PROTOCOLS, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS | CURLPROTO_FTP | CURLPROTO_FTPS));
#endif
        curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(h, CURLOPT_HTTP_VERSION, (long)CURL_HTTP_VERSION_1_1);
        curl_easy_setopt(h, CURLOPT_PROXY, proxy.c_str());
        if (!w.proxy_user.empty()) {
            curl_easy_setopt(h, CURLOPT_PROXYUSERNAME, w.proxy_user.c_str());
            curl_easy_setopt(h, CURLOPT_PROXYPASSWORD, w.proxy_password.c_str());
        }
        curl_easy_setopt(h, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
        if (pins) curl_easy_setopt(h, CURLOPT_RESOLVE, pins);
        bool verify = w.check_cert && http::tls_verify();
        curl_easy_setopt(h, CURLOPT_SSL_VERIFYPEER, verify ? 1L : 0L);
        curl_easy_setopt(h, CURLOPT_SSL_VERIFYHOST, verify ? 2L : 0L);
        std::string ca = w.ca_cert.empty() ? http::ca_file() : vfs::real(c.path(w.ca_cert));
        if (!ca.empty()) curl_easy_setopt(h, CURLOPT_CAINFO, ca.c_str());
        if (w.connect_timeout > 0) curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT_MS, (long)(w.connect_timeout * 1000));
        if (w.read_timeout > 0) {
            curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 1L);
            curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, (long)std::max(1.0, w.read_timeout));
        }
        if (w.limit_rate > 0) curl_easy_setopt(h, CURLOPT_MAX_RECV_SPEED_LARGE, (curl_off_t)w.limit_rate);
        if (w.cookies) {
            if (!cookies_loaded && !w.load_cookies.empty()) curl_easy_setopt(h, CURLOPT_COOKIEFILE, vfs::real(c.path(w.load_cookies)).c_str());
            else curl_easy_setopt(h, CURLOPT_COOKIEFILE, "");
            cookies_loaded = true;
            if (!w.save_cookies.empty()) curl_easy_setopt(h, CURLOPT_COOKIEJAR, vfs::real(c.path(w.save_cookies)).c_str());
        }
        std::string user = cred_user(u), pass = cred_pass(u);
        if (!user.empty() && r.auth == 2) {
            curl_easy_setopt(h, CURLOPT_USERNAME, user.c_str());
            curl_easy_setopt(h, CURLOPT_PASSWORD, pass.c_str());
            curl_easy_setopt(h, CURLOPT_HTTPAUTH, (long)(CURLAUTH_ANY & ~CURLAUTH_BASIC));
        }
        // The request's headers in Wget's order.
        std::vector<std::pair<std::string, std::string>> hs;
        hs.push_back({"Host", u.hostport()});
        if (!referer.empty()) hs.push_back({"Referer", referer});
        if (r.restval > 0) hs.push_back({"Range", "bytes=" + std::to_string(r.restval) + "-"});
        if (r.ims >= 0) {
            char b[64];
            struct tm g;
            int off = 0;
            broken_down(r.ims, true, g, off);
            static const char* wd[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
            static const char* mn[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
            snprintf(b, sizeof b, "%s, %02d %s %04d %02d:%02d:%02d GMT", wd[g.tm_wday % 7], g.tm_mday, mn[g.tm_mon % 12],
                     g.tm_year + 1900, g.tm_hour, g.tm_min, g.tm_sec);
            hs.push_back({"If-Modified-Since", b});
        }
        if (w.no_cache) {
            hs.push_back({"Cache-Control", "no-cache"});
            hs.push_back({"Pragma", "no-cache"});
        }
        hs.push_back({"User-Agent", ua});
        hs.push_back({"Accept", "*/*"});
        hs.push_back({"Accept-Encoding", w.compression == "none" ? "identity" : "gzip"});
        if (w.compression != "none") curl_easy_setopt(h, CURLOPT_ACCEPT_ENCODING, "");
        if (!user.empty() && r.auth == 1) hs.push_back({"Authorization", "Basic " + base64_encode(user + ":" + pass)});
        hs.push_back({"Connection", w.keep_alive ? "Keep-Alive" : "close"});
        if (!method.empty() && method != "GET" && method != "HEAD") {
            bool has_ct = false;
            for (auto& x : w.headers)
                if (starts_with(to_lower(x), "content-type:")) has_ct = true;
            if (!has_ct && !body.empty()) hs.push_back({"Content-Type", "application/x-www-form-urlencoded"});
            hs.push_back({"Content-Length", std::to_string(body.size())});
        }
        for (auto& x : w.headers) {
            size_t colon = x.find(':');
            if (colon == std::string::npos) continue;
            std::string name = trim(x.substr(0, colon)), val = trim(x.substr(colon + 1));
            bool replaced = false;
            for (auto& e : hs)
                if (to_lower(e.first) == to_lower(name)) {
                    e.second = val;
                    replaced = true;
                }
            if (!replaced) hs.push_back({name, val});
        }
        curl_slist* list = nullptr;
        for (auto& e : hs) list = curl_slist_append(list, (e.first + ": " + e.second).c_str());
        list = curl_slist_append(list, "Expect:");
        curl_easy_setopt(h, CURLOPT_HTTPHEADER, list);
        if (r.spider_head || method == "HEAD") curl_easy_setopt(h, CURLOPT_NOBODY, 1L);
        else if (!method.empty() && method != "GET") {
            curl_easy_setopt(h, CURLOPT_CUSTOMREQUEST, method.c_str());
            curl_easy_setopt(h, CURLOPT_POSTFIELDS, body.data());
            curl_easy_setopt(h, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)body.size());
        }
        curl_easy_setopt(h, CURLOPT_HEADERFUNCTION, on_header);
        curl_easy_setopt(h, CURLOPT_HEADERDATA, &r);
        curl_easy_setopt(h, CURLOPT_WRITEFUNCTION, on_body);
        curl_easy_setopt(h, CURLOPT_WRITEDATA, &r);
        curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(h, CURLOPT_XFERINFOFUNCTION, on_xfer);
        curl_easy_setopt(h, CURLOPT_XFERINFODATA, &r);
        CURLcode rc = curl_easy_perform(h);
        curl_slist_free_all(list);
        if (pins) curl_slist_free_all(pins);
        conn_open = rc == CURLE_OK && r.status > 0 && r.keepalive() && w.keep_alive;
        return rc;
    }

    void finish_file(Req& r) {
        r.prog.finish();
        if (r.own_file && r.f) fclose(r.f);
        r.f = nullptr;
        r.own_file = false;
    }

    // Downloads a URL with its redirects and retries.
    Got get(const std::string& url_str, const std::string& referer, bool recursive_ctx, bool want_body = false) {
        Got res;
        Url start;
        std::string bad;
        if (!parse_url(url_str, start, &bad)) {
            log.put(L_NOTQUIET, (bad.empty() ? url_str + ": Invalid URL." : bad + ": Unsupported scheme.") + "\n");
            res.code = 1;
            return res;
        }
        if (w.https_only && start.scheme != "https") {
            res.code = 1;
            return res;
        }
        std::string local = w.has_output_doc ? out_doc_path : local_name(start);
        bool tmp = recursive_ctx && !w.has_output_doc && !acceptable(vfs::basename(local));
        if (!w.has_output_doc && w.no_clobber && vfs::is_file(local)) {
            log.put(L_VERBOSE, "File '" + shown_name(local) + "' already there; not retrieving.\n\n");
            res.ok = true;
            res.local = local;
            res.final_url = start.key();
            res.ctype = html_suffix(local) ? "text/html" : "";
            return res;
        }
        long long restval = 0;
        int64_t ims = -1;
        if (!w.has_output_doc && !tmp) {
            vfs::Stat st = vfs::stat(local);
            if (w.cont && st.exists && !st.is_dir) restval = (long long)st.size;
            if (w.timestamping && st.exists && !st.is_dir && w.use_ims) ims = st.mtime;
        }
        if (w.start_pos >= 0) restval = w.start_pos;
        std::string body = w.body;
        if (!w.body_file.empty()) {
            if (!c.read_input(w.body_file, body)) {
                c.err.clear();
                log.put(L_NOTQUIET, "wget: " + w.body_file + ": No such file or directory\n");
                res.code = 3;
                return res;
            }
        }
        for (int attempt = 1;; attempt++) {
            if (attempt > 1) {
                double wait = std::min((double)(attempt - 1), w.waitretry);
                int64_t until = now_us() + (int64_t)(wait * 1e6);
                while (now_us() < until && c.alive()) std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            if (!c.alive()) {
                res.fatal = true;
                res.code = 1;
                return res;
            }
            Url cur = start;
            std::string method = w.method.empty() ? (w.spider && !recursive_ctx ? "" : "GET") : w.method;
            std::string send_body = body;
            std::string ref = !referer.empty() ? referer : w.referer;
            int hops = 0, auth = w.auth_no_challenge && !cred_user(start).empty() ? 1 : 0;
            bool retry = false, neterr = false, again = false;
            Req r;
            for (;;) {
                r = Req();
                r.g = this;
                r.url = cur;
                r.orig_local = local;
                r.tmp = tmp;
                r.attempt = attempt;
                r.restval = restval;
                r.ims = ims;
                r.want_body = want_body;
                r.recursive_ctx = recursive_ctx;
                r.spider_head = w.spider && !recursive_ctx;
                r.auth = auth;
                if (!again) log.put(L_VERBOSE, date_line(r, cur));
                again = false;
                CURLcode rc = perform(r, method, send_body, ref);
                last_rc_ = rc;
                if (r.act == A_AUTH_RETRY && rc == CURLE_OK) {
                    std::string scheme = to_lower(r.hdr("www-authenticate"));
                    auth = starts_with(scheme, "basic") ? 1 : 2;
                    again = true;
                    continue;
                }
                if (r.act == A_REDIRECT && rc == CURLE_OK) {
                    Url next;
                    if (!resolve(cur, r.location, next)) {
                        log.put(L_NOTQUIET, r.location + ": Unsupported scheme.\n");
                        res.code = 1;
                        return res;
                    }
                    if (++hops > w.max_redirect) {
                        log.put(L_NOTQUIET, std::to_string(w.max_redirect) + " redirections exceeded.\n");
                        res.code = 8;
                        return res;
                    }
                    if (r.status == 303 || ((r.status == 301 || r.status == 302) && method == "POST")) {
                        method = "GET";
                        send_body.clear();
                    }
                    cur = next;
                    continue;
                }
                // What went wrong, as Wget says it.
                if (rc == CURLE_COULDNT_RESOLVE_HOST && r.status == 0) {
                    res.code = 4;
                    return res;
                }
                if (rc == CURLE_ABORTED_BY_CALLBACK && !c.alive()) {
                    finish_file(r);
                    res.fatal = true;
                    res.code = 1;
                    return res;
                }
                if (rc != CURLE_OK && (r.status == 0 || r.act == A_NONE || r.act == A_AUTH_RETRY)) {
                    neterr = true;
                    long oserr = 0;
                    curl_easy_getinfo(h, CURLINFO_OS_ERRNO, &oserr);
                    if (rc == CURLE_COULDNT_CONNECT || (rc == CURLE_OPERATION_TIMEDOUT && !r.announced)) {
                        std::string why = rc == CURLE_OPERATION_TIMEDOUT ? "Connection timed out"
                                          : oserr ? strerror((int)oserr) : "Connection refused";
                        log.put(L_NOTQUIET, "failed: " + why + ".\n");
                        res.code = 4;
                        retry = !(oserr == ECONNREFUSED || (rc == CURLE_COULDNT_CONNECT && !oserr)) || w.retry_connrefused;
                    } else if (rc == CURLE_PEER_FAILED_VERIFICATION || rc == CURLE_SSL_CACERT_BADFILE
#if LIBCURL_VERSION_NUM < 0x073e00
                               || rc == CURLE_SSL_CACERT
#endif
                    ) {
                        log.put(L_VERBOSE, "connected.\n");
                        log.put(L_NOTQUIET, "ERROR: cannot verify " + cur.host + "'s certificate: " + curl_easy_strerror(rc) +
                                                "\nTo connect to " + cur.host + " insecurely, use `--no-check-certificate'.\n");
                        res.code = 5;
                        return res;
                    } else if (rc == CURLE_SSL_CONNECT_ERROR) {
                        log.put(L_VERBOSE, "connected.\n");
                        log.put(L_NOTQUIET, "Unable to establish SSL connection.\n");
                        res.code = 4;
                        retry = true;
                    } else if (rc == CURLE_GOT_NOTHING) {
                        if (!r.announced) log.put(L_VERBOSE, "connected.\nHTTP request sent, awaiting response... ");
                        log.put(L_NOTQUIET, "No data received.\n");
                        res.code = 4;
                        retry = true;
                    } else {
                        if (!r.announced) log.put(L_VERBOSE, "connected.\nHTTP request sent, awaiting response... ");
                        log.put(L_NOTQUIET, std::string("Read error (") + curl_easy_strerror(rc) + ") in headers.\n");
                        res.code = 4;
                        retry = true;
                    }
                    break;
                }
                break;
            }
            if (neterr) {
                if (!retry) return res;
                if (w.tries != kInf && attempt >= w.tries) {
                    log.put(L_VERBOSE, "Giving up.\n\n");
                    return res;
                }
                log.put(L_VERBOSE, "Retrying.\n\n");
                res.code = 0;
                continue;
            }
            res.final_url = r.url.key();
            res.ctype = r.ctype;
            switch (r.act) {
            case A_AUTH_FAIL:
                log.put(L_VERBOSE, "\n");
                log.put(L_NOTQUIET, "Username/Password Authentication Failed.\n");
                res.code = 6;
                return res;
            case A_NOT_MODIFIED:
                log.put(L_VERBOSE, "File '" + shown_name(local) + "' not modified on server. Omitting download.\n\n");
                res.ok = true;
                res.local = local;
                return res;
            case A_FULL:
                log.put(L_VERBOSE, "\n    The file is already fully retrieved; nothing to do.\n\n");
                res.ok = true;
                res.local = local;
                return res;
            case A_SPIDER_OK:
                log.put(L_VERBOSE, "Remote file exists.\n\n");
                log.put(L_NONVERBOSE, now_str() + " URL: " + r.url.str(true) + " " + std::to_string(r.status) + " " + r.reason + "\n");
                res.ok = false;
                return res;
            case A_WRITE_FAIL:
                res.code = 3;
                return res;
            case A_ERROR: {
                if (r.err_body) finish_file(r);
                if (w.spider) {
                    log.put(L_NONVERBOSE, r.url.str(true) + ":\n");
                    log.put(L_NOTQUIET, "Remote file does not exist -- broken link!!!\n");
                    log.put(L_VERBOSE, "\n");
                } else {
                    log.put(L_NONVERBOSE, r.url.str(true) + ":\n");
                    log.put(L_NOTQUIET, now_str() + " ERROR " + std::to_string(r.status) + ": " + r.reason + ".\n");
                    log.put(L_VERBOSE, "\n");
                }
                res.code = 8;
                if (w.retry_http.count(r.status) && (w.tries == kInf || attempt < w.tries)) {
                    log.put(L_VERBOSE, "Retrying.\n\n");
                    res.code = 0;
                    continue;
                }
                return res;
            }
            case A_SAVE: break;
            default:
                res.code = 1;
                return res;
            }
            // A_SAVE: the body came, or part of it.
            if (r.write_failed) {
                finish_file(r);
                log.put(L_NOTQUIET, "Cannot write to '" + shown_name(r.local) + "' (" + strerror(r.write_errno) + ").\n");
                res.code = 3;
                return res;
            }
            long long have = r.restval + r.got;
            bool complete = r.total < 0 || have >= r.total;
            double secs = since(r.t0);
            if (!complete || last_rc_ != CURLE_OK) {
                finish_file(r);
                std::string msg = now_str() + " (" + rate((double)r.got, secs) + ") - ";
                if (r.total >= 0 && last_rc_ != CURLE_PARTIAL_FILE && last_rc_ != CURLE_OK)
                    msg += "Read error at byte " + std::to_string(have) + "/" + std::to_string(r.total) + " (" + read_reason() + "). ";
                else if (r.total >= 0)
                    msg += "Connection closed at byte " + std::to_string(have) + ". ";
                else
                    msg += "Read error at byte " + std::to_string(have) + " (" + read_reason() + "). ";
                total_bytes += r.got;
                if (w.tries != kInf && attempt >= w.tries) {
                    log.put(L_VERBOSE, msg + "Giving up.\n\n");
                    res.code = 4;
                    return res;
                }
                log.put(L_VERBOSE, msg + "Retrying.\n\n");
                if (!w.has_output_doc) {
                    restval = have;
                    // The rest goes to the same file.
                    local = r.local;
                    tmp = false;
                }
                continue;
            }
            finish_file(r);
            std::string sizes = r.total >= 0 ? std::to_string(have) + "/" + std::to_string(r.total) : std::to_string(have);
            if (r.to_stdout) log.put(L_VERBOSE, now_str() + " (" + rate((double)r.got, secs) + ") - written to stdout [" + sizes + "]\n\n");
            else log.put(L_VERBOSE, now_str() + " (" + rate((double)r.got, secs) + ") - '" + shown_name(r.local) + "' saved [" + sizes + "]\n\n");
            log.put(L_NONVERBOSE, now_str() + " URL:" + r.url.str(true) + " [" + sizes + "] -> \"" +
                                      (r.to_stdout ? std::string("-") : shown_name(r.local)) + "\" [" + std::to_string(attempt) + "]\n");
            if (w.server_ts && r.last_mod >= 0 && !r.to_stdout) {
                if (out_doc) fflush(out_doc);
                vfs::set_mtime(r.local, r.last_mod);
            }
            total_files++;
            total_bytes += r.got;
            total_secs += secs;
            if (w.quota > 0 && total_bytes > w.quota) quota_hit = true;
            res.ok = true;
            res.local = r.to_stdout ? "" : r.local;
            res.tmp = r.tmp;
            if (r.want_body || r.to_stdout) {
                res.body = std::move(r.body);
                res.have_body = true;
            }
            return res;
        }
    }

    CURLcode last_rc_ = CURLE_OK;
    std::string read_reason() const {
        long oserr = 0;
        if (h) curl_easy_getinfo(h, CURLINFO_OS_ERRNO, &oserr);
        if (last_rc_ == CURLE_OPERATION_TIMEDOUT) return "Connection timed out";
        if (oserr) return strerror((int)oserr);
        return curl_easy_strerror(last_rc_);
    }

    // ── Recursion ──

    struct Item {
        std::string url, referer;
        int depth = 0;
        bool inline_ = false;
    };

    bool same_or_sub(const std::string& dir, const std::string& path) const { return starts_with(path, dir); }

    bool dir_listed(const std::vector<std::string>& list, const std::string& dir) const {
        for (auto d : list) {
            if (d.empty()) continue;
            if (d[0] != '/') d = "/" + d;
            while (d.size() > 1 && d.back() == '/') d.pop_back();
            if (has_glob_chars(d)) {
                if (fnmatch_case(d, dir, w.ignore_case) || fnmatch_case(d + "/*", dir, w.ignore_case)) return true;
            } else if (dir == d || starts_with(dir, d + "/")) {
                return true;
            }
        }
        return false;
    }

    bool load_robots(const Url& u) {
        std::string key = u.scheme + "://" + u.hostport();
        if (robots.count(key)) return true;
        robots[key] = Robots();
        log.put(L_VERBOSE, "Loading robots.txt; please ignore errors.\n");
        Got g = get(key + "/robots.txt", "", true, true);
        note(g.code);
        if (g.ok && g.have_body) robots[key] = parse_robots(g.body);
        if (g.ok && g.tmp && !g.local.empty()) {
            log.put(L_VERBOSE, "Removing " + shown_name(g.local) + ".\n");
            vfs::remove_file(g.local);
        }
        return !g.fatal;
    }

    void remove_rejected(const std::string& local) {
        log.put(L_VERBOSE, "Removing " + shown_name(local) + " since it should be rejected.\n\n");
        vfs::remove_file(local);
    }

    // Wget's checks for a link found in a page.
    bool follow(const Url& parent, const Url& start, int parent_depth, const Link& l, const Url& child, bool& fatal) {
        if (child.scheme != "http" && child.scheme != "https") return false;
        if (w.https_only && child.scheme != "https") return false;
        std::string sch;
        if (w.relative_only && (scheme_of(l.raw, sch) || starts_with(trim(l.raw), "/"))) return false;
        if (!w.span_hosts && child.host != parent.host) return false;
        if (!w.domains.empty()) {
            bool ok = false;
            for (auto& d : w.domains)
                if (ends_with(child.host, to_lower(d))) ok = true;
            if (!ok) return false;
        }
        for (auto& d : w.exclude_domains)
            if (ends_with(child.host, to_lower(d))) return false;
        if (w.no_parent && child.scheme == start.scheme && child.host == start.host && child.eff_port() == start.eff_port()) {
            std::string dir = start.path.substr(0, start.path.rfind('/') + 1);
            if (!same_or_sub(dir, child.path)) return false;
        }
        std::string cdir = child.path.substr(0, child.path.rfind('/'));
        if (cdir.empty()) cdir = "/";
        if (!w.include_dirs.empty() && !dir_listed(w.include_dirs, unescape(cdir))) return false;
        if (!w.exclude_dirs.empty() && dir_listed(w.exclude_dirs, unescape(cdir))) return false;
        std::string file = unescape(child.path.substr(child.path.rfind('/') + 1));
        if (!file.empty() &&
            !(html_suffix(file) && (w.level == kInf || parent_depth < w.level - 1 || w.page_requisites))) {
            if (!acceptable(file)) return false;
        }
        if (!w.accept_regex.empty() || !w.reject_regex.empty()) {
            // POSIX extended expressions (--regex-type=posix); a pattern
            // that is not valid filters nothing.
            std::string full = child.key(), rerr;
            int fl = Regex::kExtended | (w.ignore_case ? Regex::kIcase : 0);
            Regex ra, rr;
            if (!w.accept_regex.empty() && ra.compile(w.accept_regex, fl, rerr) && !ra.search(full.data(), full.size(), 0)) return false;
            if (!w.reject_regex.empty() && rr.compile(w.reject_regex, fl, rerr) && rr.search(full.data(), full.size(), 0)) return false;
        }
        if (w.robots) {
            if (!load_robots(child)) {
                fatal = true;
                return false;
            }
            const Robots& rb = robots[child.scheme + "://" + child.hostport()];
            if (!rb.allows(child.path + (child.has_query ? "?" + child.query : ""))) return false;
        }
        return true;
    }

    void links_of(const std::string& text, bool css, std::vector<Link>& out, std::string& base_href) const {
        if (css) css_links(text, 0, text.size(), out);
        else html_links(text, w, out, base_href);
    }

    void retrieve_tree(const std::string& start_url) {
        Url start;
        std::string bad;
        if (!parse_url(start_url, start, &bad)) {
            log.put(L_NOTQUIET, (bad.empty() ? start_url + ": Invalid URL." : bad + ": Unsupported scheme.") + "\n");
            note(1);
            return;
        }
        std::deque<Item> q;
        std::set<std::string> seen;
        seen.insert(start.key());
        q.push_back({start.str(), "", 0, false});
        int level = w.recursive ? w.level : 0;
        while (!q.empty()) {
            if (!c.alive() || cancelled) return;
            if (quota_hit) break;
            Item it = q.front();
            q.pop_front();
            Got g = get(it.url, it.referer, true);
            note(g.code);
            if (g.fatal) {
                cancelled = true;
                return;
            }
            if (!g.ok) continue;
            Url here;
            parse_url(g.final_url.empty() ? it.url : g.final_url, here);
            Url asked;
            parse_url(it.url, asked);
            if (!g.local.empty()) {
                downloaded[asked.key()] = g.local;
                downloaded[here.key()] = g.local;
            }
            bool html = is_html_type(g.ctype), css = g.ctype == "text/css";
            if (!g.local.empty() && (html || css) && !g.tmp && !w.delete_after && !w.spider) docs.push_back({g.local, here, css});
            bool any = level == kInf || it.depth < level;
            bool reqs = w.page_requisites;
            if ((html || css) && (any || reqs) && !g.local.empty()) {
                std::string text;
                vfs::read_file(g.local, text);
                std::vector<Link> links;
                std::string base_href;
                links_of(text, css, links, base_href);
                Url base = here;
                if (!base_href.empty()) {
                    Url b2;
                    if (resolve(here, html_unescape(base_href), b2)) base = b2;
                }
                for (auto& l : links) {
                    if (!any && !l.inline_) continue;
                    Url child;
                    if (!resolve(base, html_unescape(l.raw), child)) continue;
                    if (seen.count(child.key())) continue;
                    bool fatal = false;
                    bool ok = follow(here, start, it.depth, l, child, fatal);
                    if (fatal) {
                        cancelled = true;
                        return;
                    }
                    seen.insert(child.key());
                    if (!ok) continue;
                    q.push_back({child.str(), here.str(true), it.depth + 1, l.inline_});
                }
            }
            if (g.tmp && !g.local.empty()) remove_rejected(g.local);
            else if ((w.delete_after || w.spider) && !g.local.empty()) {
                log.put(L_VERBOSE, "Removing " + shown_name(g.local) + ".\n");
                vfs::remove_file(g.local);
            }
            if (w.wait > 0 && !q.empty()) pause();
        }
        if (quota_hit) log.put(L_NOTQUIET, "Download quota of " + human(w.quota) + " EXCEEDED!\n");
    }

    void pause() {
        double s = w.wait;
        if (w.random_wait) s *= 0.5 + (double)(random_u64() % 1000) / 1000.0;
        int64_t until = now_us() + (int64_t)(s * 1e6);
        while (now_us() < until && c.alive()) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    // ── -k ──

    static std::string rel_path(const std::string& from_file, const std::string& to_file) {
        std::vector<std::string> a = split(vfs::dirname(from_file), '/', false), b = split(to_file, '/', false);
        std::string name = b.empty() ? "" : b.back();
        if (!b.empty()) b.pop_back();
        size_t i = 0;
        while (i < a.size() && i < b.size() && a[i] == b[i]) i++;
        std::string r;
        for (size_t k = i; k < a.size(); k++) r += "../";
        for (size_t k = i; k < b.size(); k++) r += b[k] + "/";
        return r + name;
    }

    static std::string link_escape(const std::string& s) {
        std::string o;
        for (char ch : s) {
            if (ch == ' ') o += "%20";
            else if (ch == '%') o += "%25";
            else if (ch == '#') o += "%23";
            else if (ch == '"') o += "%22";
            else o += ch;
        }
        return o;
    }

    void convert_all() {
        int64_t t0 = now_us();
        int n = 0;
        std::vector<Doc> order;
        for (auto& d : docs)
            if (!d.css) order.push_back(d);
        for (auto& d : docs)
            if (d.css) order.push_back(d);
        std::set<std::string> done;
        for (auto& d : order) {
            if (!done.insert(d.local).second) continue;
            std::string text;
            if (!vfs::read_file(d.local, text)) continue;
            log.put(L_VERBOSE, "Converting links in " + shown_name(d.local) + "... ");
            std::vector<Link> links;
            std::string base_href;
            links_of(text, d.css, links, base_href);
            Url base = d.url;
            if (!base_href.empty()) {
                Url b2;
                if (resolve(d.url, html_unescape(base_href), b2)) base = b2;
            }
            std::sort(links.begin(), links.end(), [](const Link& x, const Link& y) { return x.pos < y.pos; });
            std::string out;
            size_t at = 0;
            int to_file = 0, to_url = 0;
            for (auto& l : links) {
                if (l.pos < at) continue;
                std::string ref = html_unescape(l.raw);
                Url t;
                if (!resolve(base, ref, t)) continue;
                std::string frag;
                size_t hash = ref.find('#');
                if (hash != std::string::npos) frag = ref.substr(hash);
                std::string sch;
                bool absolute = scheme_of(trim(ref), sch) || starts_with(trim(ref), "//");
                auto it = downloaded.find(t.key());
                std::string repl;
                if (it != downloaded.end() && vfs::exists(it->second)) {
                    if (w.convert_file_only) {
                        std::string rp = rel_path(d.local, it->second);
                        std::string orig_dir = ref.substr(0, ref.rfind('/', hash == std::string::npos ? std::string::npos : hash) + 1);
                        repl = (absolute ? orig_dir : "") + vfs::basename(rp) + frag;
                        if (!absolute) repl = ref.substr(0, ref.rfind('/') + 1) + link_escape(vfs::basename(it->second)) + frag;
                    } else {
                        repl = link_escape(rel_path(d.local, it->second)) + frag;
                    }
                    to_file++;
                } else if (!absolute) {
                    repl = t.str() + frag;
                    to_url++;
                } else {
                    continue;
                }
                out += text.substr(at, l.pos - at) + repl;
                at = l.pos + l.len;
            }
            out += text.substr(at);
            if (to_file + to_url == 0) {
                log.put(L_VERBOSE, "nothing to do.\n");
                continue;
            }
            if (w.backup_converted) vfs::copy_file(d.local, d.local + ".orig");
            c.before_write(d.local);
            vfs::write_file(d.local, out);
            log.put(L_VERBOSE, std::to_string(to_file + to_url) + ".\n" + std::to_string(to_file) + "-" + std::to_string(to_url) + "\n");
            n++;
        }
        char b[32];
        snprintf(b, sizeof b, "%.0f", since(t0));
        log.put(L_VERBOSE, "Converted links in " + std::to_string(n) + " files in " + b + " seconds.\n");
    }

    // ── The run ──

    int run(int64_t started) {
        if (!w.log_file.empty() || w.background) {
            std::string lf = w.log_file.empty() ? "wget-log" : w.log_file;
            if (w.background) live_err(c, "Output will be written to '" + lf + "'.\n");
            std::string p = c.path(lf);
            c.before_write(p);
            log.f = fopen(vfs::real(p).c_str(), w.log_append ? "ab" : "wb");
            if (!log.f) {
                live_err(c, "wget: " + lf + ": " + strerror(errno) + "\n");
                return 3;
            }
        }
        std::vector<std::string> urls = w.urls;
        if (!w.input_file.empty()) {
            std::string data;
            if (!c.read_input(w.input_file, data)) {
                c.err.clear();
                log.put(L_NOTQUIET, w.input_file + ": No such file or directory\n");
                return 3;
            }
            bool as_html = w.force_html || html_suffix(w.input_file);
            if (as_html) {
                std::vector<Link> links;
                std::string base_href;
                html_links(data, w, links, base_href);
                Url base;
                bool has_base = parse_url(!base_href.empty() ? base_href : w.base, base) && !(base_href.empty() && w.base.empty());
                for (auto& l : links) {
                    Url t;
                    if (has_base ? resolve(base, html_unescape(l.raw), t) : parse_url(html_unescape(l.raw), t)) urls.push_back(t.str());
                }
            } else {
                for (auto& line : split_lines(data)) {
                    std::string s = trim(line);
                    if (s.empty()) continue;
                    if (!w.base.empty()) {
                        Url b, t;
                        if (parse_url(w.base, b) && resolve(b, s, t)) s = t.str();
                    }
                    urls.push_back(s);
                }
            }
        }
        if (urls.empty()) {
            live_err(c, std::string("wget: missing URL\n") + kUsage);
            return 1;
        }
        if (w.has_output_doc) {
            if (w.output_doc == "-") {
                out_stdout = true;
            } else {
                out_doc_path = c.path(w.output_doc);
                c.before_write(out_doc_path);
                out_doc = fopen(vfs::real(out_doc_path).c_str(), w.cont ? "ab" : "wb");
                if (!out_doc) {
                    live_err(c, w.output_doc + ": " + strerror(errno) + "\n");
                    return 3;
                }
            }
            if (w.timestamping) {
                log.put(L_NOTQUIET, "WARNING: timestamping does nothing in combination with -O. See the manual\nfor details.\n\n");
                w.timestamping = false;
            }
            if (w.recursive || w.page_requisites)
                log.put(L_NOTQUIET,
                        "WARNING: combining -O with -r or -p will mean that all downloaded content\nwill be placed in the "
                        "single file you specified.\n\n");
        }
        if (w.spider) log.put(L_VERBOSE, "Spider mode enabled. Check if remote file exists.\n");
        for (size_t i = 0; i < urls.size(); i++) {
            if (!c.alive() || cancelled || quota_hit) break;
            if (w.recursive || w.page_requisites) {
                retrieve_tree(urls[i]);
            } else {
                Got g = get(urls[i], "", false);
                note(g.code);
                if (g.fatal) break;
            }
            if (w.wait > 0 && i + 1 < urls.size()) pause();
        }
        if (!c.alive()) note(1);
        if ((w.recursive || w.page_requisites || urls.size() > 1 || !w.input_file.empty()) && total_bytes > 0) {
            std::string s = "FINISHED --" + now_str() + "--\nTotal wall clock time: " + secs_str(since(started)) + "\n";
            s += "Downloaded: " + std::to_string(total_files) + " files, " + human(total_bytes) + " in " + secs_str(total_secs) +
                     " (" + rate((double)total_bytes, total_secs) + ")\n";
            log.put(L_NOTQUIET, s);
        }
        if (w.convert_links && !w.has_output_doc && !docs.empty()) convert_all();
        if (out_doc) {
            fclose(out_doc);
            out_doc = nullptr;
        }
        return final_code;
    }
};

size_t on_header(char* p, size_t sz, size_t n, void* u) {
    Req& r = *(Req*)u;
    Wget& g = *r.g;
    size_t len = sz * n;
    std::string line(p, len);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    if (starts_with(line, "HTTP/")) {
        if (!r.announced) {
            g.log.put(L_VERBOSE, "connected.\n");
            std::string proxy = g.proxy_for(r.url);
            g.log.put(L_VERBOSE, std::string(!proxy.empty() && r.url.scheme == "http" ? "Proxy" : "HTTP") +
                                     " request sent, awaiting response... ");
            r.announced = true;
        }
        size_t sp = line.find(' ');
        r.http10 = starts_with(line, "HTTP/1.0");
        r.status = sp == std::string::npos ? 0 : atoi(line.c_str() + sp + 1);
        size_t sp2 = sp == std::string::npos ? std::string::npos : line.find(' ', sp + 1);
        r.reason = sp2 == std::string::npos ? "" : line.substr(sp2 + 1);
        r.hdrs.clear();
        r.any_headers = true;
        if (g.w.server_response) {
            g.log.put(L_VERBOSE, "\n");
            g.log.put(L_NOTQUIET, "  " + line + "\n");
        }
        return len;
    }
    if (line.empty()) return g.headers_done(r) ? len : 0;
    size_t colon = line.find(':');
    if (colon != std::string::npos) r.hdrs.push_back({trim(line.substr(0, colon)), trim(line.substr(colon + 1))});
    if (g.w.server_response) g.log.put(L_NOTQUIET, "  " + line + "\n");
    return len;
}

size_t on_body(char* p, size_t sz, size_t n, void* u) {
    Req& r = *(Req*)u;
    size_t len = sz * n;
    if (r.act != A_SAVE && !(r.act == A_ERROR && r.err_body)) return len;
    if (r.to_stdout) {
        live_out(r.g->c).append(p, len);
        r.g->c.flush();
    } else if (r.f) {
        if (fwrite(p, 1, len, r.f) != len) {
            r.write_failed = true;
            r.write_errno = errno;
            return 0;
        }
    }
    if (r.want_body || r.to_stdout) r.body.append(p, len);
    r.got += (long long)len;
    r.prog.update((long long)len);
    return len;
}

int on_xfer(void* u, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    Req& r = *(Req*)u;
    return r.g->c.alive() ? 0 : 1;
}

const char* const kHelp =
    "wget for nxsh: downloads as GNU Wget 1.21 makes them, on libcurl.\n"
    "Usage: wget [OPTION]... [URL]...\n"
    "\n"
    "Startup:\n"
    "  -V,  --version                   display the version and exit\n"
    "  -h,  --help                      print this help\n"
    "  -e,  --execute=COMMAND           execute a `.wgetrc'-style command (robots=off)\n"
    "\n"
    "Logging and input file:\n"
    "  -o,  --output-file=FILE          log messages to FILE\n"
    "  -a,  --append-output=FILE        append messages to FILE\n"
    "  -q,  --quiet                     quiet (no output)\n"
    "  -v,  --verbose                   be verbose (this is the default)\n"
    "  -nv, --no-verbose                turn off verboseness, without being quiet\n"
    "  -i,  --input-file=FILE           download URLs found in local or external FILE\n"
    "  -F,  --force-html                treat input file as HTML\n"
    "  -B,  --base=URL                  resolves HTML input-file links relative to URL\n"
    "\n"
    "Download:\n"
    "  -t,  --tries=NUMBER              set number of retries to NUMBER (0 unlimits)\n"
    "       --retry-connrefused         retry even if connection is refused\n"
    "       --retry-on-http-error=ERRORS    comma-separated list of HTTP errors to retry\n"
    "  -O,  --output-document=FILE      write documents to FILE\n"
    "  -nc, --no-clobber                skip downloads that would download to existing files\n"
    "  -c,  --continue                  resume getting a partially-downloaded file\n"
    "       --start-pos=OFFSET          start downloading from zero-based position OFFSET\n"
    "       --progress=TYPE             select progress gauge type (dot, dot:mega, bar)\n"
    "       --show-progress             display the progress bar in any verbosity mode\n"
    "  -N,  --timestamping              don't re-retrieve files unless newer than local\n"
    "       --no-if-modified-since      don't use conditional if-modified-since get requests\n"
    "       --no-use-server-timestamps  don't set the local file's timestamp by the one on the server\n"
    "  -S,  --server-response           print server response\n"
    "       --spider                    don't download anything\n"
    "  -T,  --timeout=SECONDS           set all timeout values to SECONDS\n"
    "       --connect-timeout=SECS      set the connect timeout to SECS\n"
    "       --read-timeout=SECS         set the read timeout to SECS\n"
    "  -w,  --wait=SECONDS              wait SECONDS between retrievals\n"
    "       --waitretry=SECONDS         wait 1..SECONDS between retries of a retrieval\n"
    "       --random-wait               wait from 0.5*WAIT...1.5*WAIT secs between retrievals\n"
    "       --no-proxy                  explicitly turn off proxy\n"
    "  -Q,  --quota=NUMBER              set retrieval quota to NUMBER\n"
    "       --limit-rate=RATE           limit download rate to RATE\n"
    "       --restrict-file-names=OS    restrict chars in file names to ones OS allows\n"
    "       --ignore-case               ignore case when matching files/directories\n"
    "       --user=USER                 set both ftp and http user to USER\n"
    "       --password=PASS             set both ftp and http password to PASS\n"
    "       --ask-password              prompt for passwords\n"
    "\n"
    "Directories:\n"
    "  -nd, --no-directories            don't create directories\n"
    "  -x,  --force-directories         force creation of directories\n"
    "  -nH, --no-host-directories       don't create host directories\n"
    "       --protocol-directories      use protocol name in directories\n"
    "  -P,  --directory-prefix=PREFIX   save files to PREFIX/..\n"
    "       --cut-dirs=NUMBER           ignore NUMBER remote directory components\n"
    "\n"
    "HTTP options:\n"
    "       --http-user=USER            set http user to USER\n"
    "       --http-password=PASS        set http password to PASS\n"
    "       --no-cache                  disallow server-cached data\n"
    "       --default-page=NAME         change the default page name (normally this is 'index.html'.)\n"
    "  -E,  --adjust-extension          save HTML/CSS documents with proper extensions\n"
    "       --ignore-length             ignore 'Content-Length' header field\n"
    "       --header=STRING             insert STRING among the headers\n"
    "       --compression=TYPE          choose compression, one of auto, gzip and none. (default: none)\n"
    "       --max-redirect              maximum redirections allowed per page\n"
    "       --proxy-user=USER           set USER as proxy username\n"
    "       --proxy-password=PASS       set PASS as proxy password\n"
    "       --referer=URL               include 'Referer: URL' header in HTTP request\n"
    "  -U,  --user-agent=AGENT          identify as AGENT instead of Wget/VERSION\n"
    "       --no-http-keep-alive        disable HTTP keep-alive (persistent connections)\n"
    "       --no-cookies                don't use cookies\n"
    "       --load-cookies=FILE         load cookies from FILE before session\n"
    "       --save-cookies=FILE         save cookies to FILE after session\n"
    "       --post-data=STRING          use the POST method; send STRING as the data\n"
    "       --post-file=FILE            use the POST method; send contents of FILE\n"
    "       --method=HTTPMethod         use method \"HTTPMethod\" in the request\n"
    "       --body-data=STRING          send STRING as data. --method MUST be set\n"
    "       --body-file=FILE            send contents of FILE. --method MUST be set\n"
    "       --content-disposition       honor the Content-Disposition header when\n"
    "                                     choosing local file names\n"
    "       --content-on-error          output the received content on server errors\n"
    "       --auth-no-challenge         send Basic HTTP authentication information\n"
    "                                     without first waiting for the server's challenge\n"
    "\n"
    "HTTPS (SSL/TLS) options:\n"
    "       --no-check-certificate      don't validate the server's certificate\n"
    "       --ca-certificate=FILE       file with the bundle of CAs\n"
    "       --https-only                only follow secure HTTPS links\n"
    "\n"
    "Recursive download:\n"
    "  -r,  --recursive                 specify recursive download\n"
    "  -l,  --level=NUMBER              maximum recursion depth (inf or 0 for infinite)\n"
    "       --delete-after              delete files locally after downloading them\n"
    "  -k,  --convert-links             make links in downloaded HTML or CSS point to\n"
    "                                     local files\n"
    "       --convert-file-only         convert the file part of the URLs only\n"
    "  -K,  --backup-converted          before converting file X, back up as X.orig\n"
    "  -m,  --mirror                    shortcut for -N -r -l inf --no-remove-listing\n"
    "  -p,  --page-requisites           get all images, etc. needed to display HTML page\n"
    "\n"
    "Recursive accept/reject:\n"
    "  -A,  --accept=LIST               comma-separated list of accepted extensions\n"
    "  -R,  --reject=LIST               comma-separated list of rejected extensions\n"
    "       --accept-regex=REGEX        regex matching accepted URLs\n"
    "       --reject-regex=REGEX        regex matching rejected URLs\n"
    "  -D,  --domains=LIST              comma-separated list of accepted domains\n"
    "       --exclude-domains=LIST      comma-separated list of rejected domains\n"
    "       --follow-tags=LIST          comma-separated list of followed HTML tags\n"
    "       --ignore-tags=LIST          comma-separated list of ignored HTML tags\n"
    "  -H,  --span-hosts                go to foreign hosts when recursive\n"
    "  -L,  --relative                  follow relative links only\n"
    "  -I,  --include-directories=LIST  list of allowed directories\n"
    "  -X,  --exclude-directories=LIST  list of excluded directories\n"
    "  -np, --no-parent                 don't ascend to the parent directory\n"
    "\n"
    "Files go to the SD card; at a terminal the progress is a bar, elsewhere dots.\n";

}  // namespace

int c_wget(Cmd& c) {
    int64_t started = now_us();
    W w;
    int rc = parse_args(c, w, c.args);
    if (rc >= 0) return rc;
    if (w.want_help) {
        live_out(c) += kHelp;
        return 0;
    }
    if (w.want_version) {
        live_out(c) += std::string("wget (nxsh, OpenCodeNX ") + updater::current_version() + ") on " + curl_version() +
                       "\nGNU Wget 1.21's command line and output, written for nxsh; no code of GNU Wget is used.\n";
        return 0;
    }
    if (w.ask_password && c.sh->opt.tty) {
        std::string pw;
        Tty::LineOpts lo;
        lo.echo = false;
        std::string who = !w.http_user.empty() ? w.http_user : w.user;
        if (c.sh->opt.tty->read_line("Password for user '" + who + "': ", pw, lo)) {
            w.password = pw;
            w.has_password = true;
        }
        live_err(c, "\n");
    }
    Wget g(c, w);
    return g.run(started);
}

}  // namespace oc::nxsh
