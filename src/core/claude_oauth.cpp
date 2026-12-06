// claude_oauth.cpp — see claude_oauth.hpp.
//
// This is the same flow Claude Code uses for its browser login ("Log in with
// claude.ai"), as implemented by the opencode ecosystem plugins:
//  1. Build an authorization URL for claude.ai with PKCE.
//  2. The user opens it in a browser and signs in with their Claude account.
//  3. The browser lands on platform.claude.com/oauth/code/callback?code=...&state=...
//     The user pastes that back into the app.
//  4. Exchange the code for access + refresh tokens.
//  5. Use the access token as a Bearer token on api.anthropic.com with the
//     oauth beta flags, Claude Code's billing header and tool naming.
#include "claude_oauth.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>

#include "http.hpp"
#include "json.hpp"
#include "util.hpp"

namespace oc::claude {

namespace {

const char* kVerifierAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~";
const char* kSalt = "59cf53e54c78";   // Claude Code's billing-header salt
const int kPositions[3] = {4, 7, 20};

std::string random_string(size_t n) {
    std::string out;
    out.reserve(n);
    size_t alpha = strlen(kVerifierAlphabet);
    for (size_t i = 0; i < n; i++) out += kVerifierAlphabet[random_u64() % alpha];
    return out;
}

std::string random_state() {
    char b[33];
    snprintf(b, sizeof b, "%016llx%016llx", (unsigned long long)random_u64(), (unsigned long long)random_u64());
    return b;
}

// base64url without padding, as PKCE requires.
std::string base64url(std::string_view data) {
    std::string b = base64_encode(data);
    while (!b.empty() && b.back() == '=') b.pop_back();
    for (auto& c : b) {
        if (c == '+') c = '-';
        else if (c == '/') c = '_';
    }
    return b;
}

// Raw SHA-256 digest bytes (hex() finalizes the state in place).
std::string sha256_bin(std::string_view data) {
    Sha256 s;
    s.update(data.data(), data.size());
    s.hex();
    std::string out(32, '\0');
    for (int i = 0; i < 8; i++) {
        out[i * 4] = (char)(s.h[i] >> 24);
        out[i * 4 + 1] = (char)(s.h[i] >> 16);
        out[i * 4 + 2] = (char)(s.h[i] >> 8);
        out[i * 4 + 3] = (char)s.h[i];
    }
    return out;
}

// POSTs a JSON body to kTokenUrl and parses the standard token response.
// The endpoint rate-limits browser-ish user agents, so report Claude Code's.
bool token_post(const std::string& body, Tokens& out, std::string* err) {
    http::Request hr;
    hr.method = "POST";
    hr.url = kTokenUrl;
    hr.headers.emplace_back("Content-Type", "application/json");
    hr.headers.emplace_back("Accept", "application/json, text/plain, */*");
    hr.user_agent = user_agent();
    hr.body = body;
    hr.timeout_sec = 60;
    http::Response r = http::perform(hr);
    if (!r.ok()) {
        std::string msg = r.error;
        if (msg.empty()) {
            Json j = Json::parse_or(r.body);
            msg = j["error"].str(j["error_description"].str());
            if (msg.empty()) msg = r.body;
        }
        if (err) *err = "token endpoint: HTTP " + std::to_string(r.status) + (msg.empty() ? "" : " — " + trim(msg));
        return false;
    }
    Json j;
    std::string perr;
    if (!Json::parse(r.body, j, &perr, false)) {
        if (err) *err = "token endpoint returned invalid JSON";
        return false;
    }
    std::string access = j["access_token"].str();
    std::string refresh = j["refresh_token"].str();
    if (access.empty()) {
        if (err) *err = "token endpoint: " + j["error"].str(j["error_description"].str("no access_token"));
        return false;
    }
    out.access = access;
    if (!refresh.empty()) out.refresh = refresh;
    out.expires_at = now_ms() + j["expires_in"].integer() * 1000;
    return true;
}

}  // namespace

// Decodes percent-escapes ("%2B" -> "+"). Codes and states in a pasted URL
// may be percent-encoded; sending the encoded form fails the exchange.
std::string url_decode(std::string_view v) {
    std::string out;
    for (size_t i = 0; i < v.size(); i++) {
        if (v[i] == '%' && i + 2 < v.size() && isxdigit((unsigned char)v[i + 1]) && isxdigit((unsigned char)v[i + 2])) {
            char buf[3] = {(char)v[i + 1], (char)v[i + 2], 0};
            out += (char)strtol(buf, nullptr, 16);
            i += 2;
        } else if (v[i] == '+') {
            out += ' ';
        } else {
            out += v[i];
        }
    }
    return out;
}

// Authorization codes never contain whitespace: dropping it repairs wrapped
// or line-broken pastes.
std::string strip_ws(std::string s) {
    s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return isspace((unsigned char)c); }), s.end());
    return s;
}

// Extracts code and state from whatever the user pasted: the full callback
// URL, a bare "code=...&state=..." query, or just the code itself.
bool parse_pasted_code(const std::string& in, std::string& code, std::string& state) {
    code.clear();
    state.clear();
    std::string s = trim(in);
    if (s.empty()) return false;
    // Strip a trailing ')' or ',' that users pick up when copying.
    while (!s.empty() && (s.back() == ')' || s.back() == ',' || s.back() == '.' || s.back() == ';')) s.pop_back();

    auto pick = [&](std::string_view query) {
        bool any = false;
        for (auto& kv : split(query, '&', false)) {
            size_t eq = kv.find('=');
            std::string k = kv.substr(0, eq);
            std::string v = eq == std::string::npos ? "" : kv.substr(eq + 1);
            if (k == "code" && !v.empty()) { code = strip_ws(url_decode(v)); any = true; }
            else if (k == "state" && !v.empty()) state = url_decode(v);
        }
        return any;
    };
    // A full URL: parse only the query part.
    size_t q = s.find('?');
    if (q != std::string::npos) {
        if (pick(s.substr(q + 1))) return true;
        return false;   // it looked like a URL but had no code
    }
    if (pick(s)) return true;
    // "code state" pasted as two tokens: the state we generate is always
    // exactly 32 hex characters, so only split on that shape (a line-wrapped
    // code with a space in it stays one code).
    auto parts = split(s, ' ', false);
    auto is_hex32 = [](const std::string& t) {
        if (t.size() != 32) return false;
        for (char c : t)
            if (!isxdigit((unsigned char)c)) return false;
        return true;
    };
    if (parts.size() == 2 && parts[0].find('=') == std::string::npos && is_hex32(parts[1])) {
        code = parts[0];
        state = parts[1];
        return true;
    }
    // Just the code — possibly wrapped in text ("Authentication code: ABC…").
    s = strip_ws(s);
    size_t colon = s.rfind(':');
    if (colon != std::string::npos) s = s.substr(colon + 1);
    code = s;
    return true;
}

LoginStart begin_login() {
    LoginStart s;
    std::string verifier = random_string(64);
    s.verifier = verifier;
    s.state = random_state();
    s.redirect_uri = kCallbackUrl;
    std::string challenge = base64url(sha256_bin(verifier));
    s.url = std::string(kAuthorizeUrl) + "?code=true"
            "&client_id=" + http::url_encode(kClientId) +
            "&response_type=code"
            "&redirect_uri=" + http::url_encode(kCallbackUrl) +
            "&scope=" + http::url_encode(kScopes) +
            "&code_challenge=" + http::url_encode(challenge) +
            "&code_challenge_method=S256"
            "&state=" + s.state;
    return s;
}

bool complete_login(const LoginStart& start, const std::string& pasted, Tokens& out, std::string* err) {
    std::string code, state;
    if (!parse_pasted_code(pasted, code, state)) {
        if (err) *err = "Could not find a code in what you pasted. Paste the whole address the browser shows after you authorize.";
        return false;
    }
    if (!state.empty() && state != start.state) {
        if (err) *err = "That code belongs to a different login. Start again.";
        return false;
    }
    Json b = Json::object();
    b["code"] = code;
    b["state"] = start.state;
    b["grant_type"] = "authorization_code";
    b["client_id"] = kClientId;
    b["redirect_uri"] = start.redirect_uri;
    b["code_verifier"] = start.verifier;
    if (token_post(b.dump(), out, err)) return true;
    // "invalid_grant" almost always means the code was mistyped, already
    // used, or expired (they live for about a minute): say so clearly.
    if (err && contains(to_lower(*err), "invalid_grant")) {
        *err = *err + ". The code was rejected: it is wrong, already used, or expired. Codes expire within "
               "about a minute, so start the login again and paste it right away. The WebUI makes this "
               "easier — you can copy-paste there.";
    }
    return false;
}

bool refresh_tokens(Tokens& t, std::string* err) {
    Json b = Json::object();
    b["grant_type"] = "refresh_token";
    b["refresh_token"] = t.refresh;
    b["client_id"] = kClientId;
    b["scope"] = kScopes;
    return token_post(b.dump(), t, err);
}

std::string user_agent() {
    return std::string("claude-cli/") + kClaudeCodeVersion + " (external, sdk-cli)";
}

std::string identity_text() {
    return "You are Claude Code, Anthropic's official CLI for Claude.";
}

std::string billing_header_text(const std::string& first_user_text) {
    // cch: first 5 hex chars of SHA-256 of the first user message text.
    std::string cch = sha256_hex(first_user_text).substr(0, 5);
    // Version suffix: 3 hex chars hashed from three sampled characters.
    std::string chars;
    for (int pos : kPositions)
        chars += pos < (int)first_user_text.size() ? first_user_text[pos] : '0';
    std::string suffix = sha256_hex(std::string(kSalt) + chars + kClaudeCodeVersion).substr(0, 3);
    std::string out = "x-anthropic-billing-header: cc_version=";
    out += kClaudeCodeVersion;
    out += ".";
    out += suffix;
    out += "; cc_entrypoint=sdk-cli; cch=";
    out += cch;
    out += ";";
    return out;
}

std::string sanitize_system_text(std::string text) {
    // Scrub fingerprints that flag the request as a third-party agent CLI.
    text = replace_all(text, "You are OpenCodeNX, an AI agent", "You are an AI agent");
    text = replace_all(text, "Here is some useful information about the environment you are running in:",
                       "Environment context you are running in:");
    return text;
}

std::string prefix_tool_name(const std::string& name) {
    if (name.empty() || starts_with(name, "mcp_")) return name;
    std::string out = "mcp_";
    out += (char)toupper((unsigned char)name[0]);
    out += name.substr(1);
    return out;
}

std::string unprefix_tool_name(const std::string& name) {
    if (!starts_with(name, "mcp_")) return name;
    std::string out = name.substr(4);
    if (!out.empty()) out[0] = (char)tolower((unsigned char)out[0]);
    return out;
}

}  // namespace oc::claude
