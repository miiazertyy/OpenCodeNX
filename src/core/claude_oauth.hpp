// claude_oauth.hpp — "Log in with claude.ai": OAuth 2.0 + PKCE against
// claude.ai, exactly like Claude Code's browser login. The user signs in with
// their Claude Pro/Max account (no Anthropic API key), the browser redirects
// to a page showing an authorization code, and that code is pasted back.
// The resulting token is a Bearer token for api.anthropic.com's Messages API.
#pragma once
#include <cstdint>
#include <string>

namespace oc::claude {

// The OAuth client id of Claude Code's public client (used by the claude.ai
// login flow). Anthropic does not hand out new client ids for this flow, so
// every community client (OpenCode plugins etc.) shares this one.
constexpr const char* kClientId = "9d1c250a-e61b-44d9-88ed-5944d1962f5e";
constexpr const char* kAuthorizeUrl = "https://claude.ai/oauth/authorize";
constexpr const char* kCallbackUrl = "https://platform.claude.com/oauth/code/callback";
constexpr const char* kTokenUrl = "https://platform.claude.com/v1/oauth/token";
// Same set the current opencode-anthropic-oauth plugin uses (it works today;
// org:create_api_key is intentionally absent).
constexpr const char* kScopes =
    "user:profile user:inference user:sessions:claude_code user:mcp_servers user:file_upload";
// Version we report to Anthropic (gates new models; keep near the latest
// Claude Code release). Used for the user-agent.
constexpr const char* kClaudeCodeVersion = "2.1.337";

// Beta flags subscription requests must carry (the current OpenCode plugin's set).
constexpr const char* kBetas =
    "claude-code-20250219,oauth-2025-04-20,interleaved-thinking-2025-05-14,"
    "prompt-caching-scope-2026-01-05";

// The user-agent reported on token requests and model requests.
std::string user_agent();

// One pending login: the URL to open in a browser plus the secrets needed to
// finish the exchange once the user pastes the code back.
struct LoginStart {
    std::string url;            // https://claude.ai/oauth/authorize?...
    std::string state;
    std::string verifier;
    std::string redirect_uri;
};

// An OAuth credential.
struct Tokens {
    std::string access;
    std::string refresh;
    int64_t expires_at = 0;     // unix ms
    bool ok() const { return !access.empty(); }
};

// Builds the authorization URL (no network). The user opens `out.url`,
// logs in with their claude.ai account, and pastes the resulting code
// (the callback URL, or the code itself) back into the app.
LoginStart begin_login();

// Exchanges the pasted code for tokens. `pasted` may be the full callback
// URL ("https://platform.claude.com/oauth/code/callback?code=...&state=..."),
// a bare "code=...&state=..." query, or just the code.
bool complete_login(const LoginStart& start, const std::string& pasted, Tokens& out, std::string* err);

// Pulls the authorization code and (optional) state out of whatever the user
// pasted. Exposed for tests.
bool parse_pasted_code(const std::string& in, std::string& code, std::string& state);

// Refreshes an expired access token. Refresh tokens rotate: `t` is updated
// in place and must be persisted afterwards.
bool refresh_tokens(Tokens& t, std::string* err);

// ─── Claude Code request-shaping (subscription requests) ─────────────────────
// Subscription tokens go through the same server-side checks as Claude Code,
// so requests must look like Claude Code's: its identity as the first system
// block and its canonical tool names (pi-mono/cchistory style, no mcp_).

std::string identity_text();                                        // "You are Claude Code, ..."
std::string sanitize_system_text(std::string text);                 // scrub third-party fingerprints
std::string to_cc_tool_name(const std::string& name);               // read -> Read, shell -> Bash
std::string from_cc_tool_name(const std::string& name);             // Bash -> shell

}  // namespace oc::claude
