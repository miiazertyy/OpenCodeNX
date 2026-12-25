// devinstaller.hpp: OpenCodeNX Dev Installer, a small homebrew that puts the newest
// build of `main` from GitHub Actions on the SD card, between releases.
//
// GitHub keeps each build's OpenCodeNX.nro as an artifact, a zip named
// OpenCodeNX-dev-<commit>. This finds the newest one made by a push to main
// (GET /repos/miiazertyy/OpenCodeNX/actions/artifacts, which needs no
// sign-in), downloads its zip, checks the zip's SHA-256 against the digest
// GitHub's API gives for it, unpacks OpenCodeNX.nro from it onto the SD card
// (checking its CRC-32, its size and its NRO header) and puts it in the
// app's place. GitHub serves artifact zips only to someone signed in, so the
// zip comes through nightly.link (a free service that serves public repos'
// artifacts) unless a GitHub token is on the SD card; the SHA-256 check
// means whoever passes it on can't change it.
//
// Everything here is portable C++ on libcurl and zlib, so the host tests run
// it against a pretend GitHub; main.cpp is the console's screen.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "../../src/core/json.hpp"

namespace devinstaller {

constexpr const char* kRepo = "miiazertyy/OpenCodeNX";
constexpr const char* kNro = "OpenCodeNX.nro";
constexpr const char* kSelf = "OpenCodeNX-DevInstaller.nro";   // the Dev Installer itself

// Where the requests go (tests point them at a pretend server).
struct Source {
    std::string api = "https://api.github.com";
    std::string proxy = "https://nightly.link";
    std::string token;   // a GitHub token: the zip comes straight from GitHub
};

struct Build {
    uint64_t artifact = 0, run = 0, size = 0;   // size: the zip's
    std::string name;      // "OpenCodeNX-dev-9e701dc"
    std::string version;   // "dev-9e701dc", as the app shows it
    std::string commit;    // the full commit id
    std::string sha256;    // the zip's, hex, from GitHub ("" when it gave none)
    std::string made;      // when, "2026-12-18T16:51:46Z"
};

// The newest build of main in GitHub's artifact list: named
// OpenCodeNX-dev-<7 hex digits>, not expired, made by a push to main.
bool newest_build(const oc::Json& list, Build& out, std::string& err);
// The newest Dev Installer itself: the artifact OpenCodeNX-DevInstaller of a push to
// main, not expired. Its version is "dev-" and its commit's first 7 digits,
// as the build workflow gives it.
bool newest_self(const oc::Json& list, Build& out);
// Its run as the screen says it: "passed", "failed", "still running", ...
std::string run_state(const oc::Json& run);
// Where its zip comes from: GitHub with a token, else the proxy.
std::string zip_url(const Source& src, const Build& b);

// nightly.link itself failing (it answers 502-504, often after a minute, or
// doesn't answer): the error then starts "nightly.link", says it's that
// service and not the console, and what to do.
bool proxy_down(const std::string& err);

// GitHub's API: a JSON answer, or why not ("GitHub answered 403: API rate
// limit exceeded ...").
bool get_json(const Source& src, const std::string& path, oc::Json& out, std::string& err);
// Downloads url to path (through path + ".part"), checking the size and, when
// given, the SHA-256 (hex). progress(done, total) returns false to stop.
bool download(const Source& src, const std::string& url, const std::string& path, uint64_t size,
              const std::string& sha256, const std::function<bool(uint64_t, uint64_t)>& progress, std::string& err);

// How fetch_nro downloads.
struct Fetch {
    int connections = 4;          // at once, each with its own part of the zip
    uint64_t chunk = 2u << 20;    // bytes a request asks for
    int retries = 4;              // a part that breaks is asked for again from where it stopped
    std::function<void(int)> on_thread;   // first thing in each download thread (the console spreads them over its cores)
    std::string entry = kNro;     // the file to unpack from the zip
};
// The fast way: the zip comes into memory over several connections at once
// (byte ranges; one connection when the server doesn't take them), is
// checked against its size and SHA-256, and OpenCodeNX.nro is unpacked from
// it to out_path (through out_path + ".part") while the rest still comes,
// checking its CRC-32, size and NRO header. progress(done, total) returns
// false to stop.
bool fetch_nro(const Source& src, const std::string& url, uint64_t size, const std::string& sha256,
               const std::string& out_path, const std::function<bool(uint64_t, uint64_t)>& progress,
               std::string& err, const Fetch& opt = Fetch());

// ---- a GitHub token, from a page on the local network or the keyboard ----

// Where GitHub makes one, filled in: a classic token with no box ticked,
// which reads public repositories and nothing else.
extern const char* kTokenUrl;
// The token as pasted or typed: spaces, quotes and a "Bearer " before it
// taken off. "" and err when it can't be one (GitHub's are letters, digits
// and _).
std::string clean_token(const std::string& in, std::string& err);
// Whether GitHub hands over this repository's builds with it: the zip of
// artifact (0: the list of builds). err says why not, for the person.
bool check_token(const Source& src, const std::string& token, uint64_t artifact, std::string& err);

// The page a phone or PC pastes the token into: GET /<code> is the page,
// POST /<code>/token sends it (JSON {"token"}; the answer is {"ok",
// "message"}). It answers one request at a time, from the caller's loop.
class TokenPage {
public:
    // on_token(token, message): checks and keeps the token, true when it did;
    // message is what the page shows.
    using OnToken = std::function<bool(const std::string& token, std::string& message)>;
    TokenPage() = default;
    TokenPage(const TokenPage&) = delete;
    TokenPage& operator=(const TokenPage&) = delete;
    ~TokenPage();
    // Listens on every address, on the first free port of port_from..+9 (0:
    // any one). code is the secret in the page's address.
    bool start(int port_from, const std::string& code, std::string& err);
    void stop();
    bool running() const { return fd_ >= 0; }
    int port() const { return port_; }
    std::string path() const { return "/" + code_; }
    // Answers a request, if one comes within wait_ms.
    void step(int wait_ms, const OnToken& on_token);

private:
    int fd_ = -1, port_ = 0;
    std::string code_;
};
std::string token_page_html();

// Unpacks OpenCodeNX.nro from the artifact's zip to out_path (through
// out_path + ".part"), checking its CRC-32 and size, and that it's an NRO.
bool unpack_nro(const std::string& zip_path, const std::string& out_path, std::string& err, const std::string& name = kNro);
bool is_nro(const std::string& path);
// The version an NRO's NACP gives ("dev-9e701dc", "0.2.0"); "" when unknown.
std::string nro_version(const std::string& path);
// new_path takes target's place: target becomes target.old, new_path is
// renamed to target, and the old copy is removed. A failure puts it back.
bool install(const std::string& new_path, const std::string& target, std::string& err);

}  // namespace devinstaller
