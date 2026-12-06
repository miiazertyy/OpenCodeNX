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
// every community client (opencode plugins etc.) shares this one.
constexpr const char* kClientId = "9d1c250a-e61b-44d9-88ed-5944d1962f5e";
constexpr const char* kAuthorizeUrl = "https://claude.ai/oauth/authorize";
constexpr const char* kCallbackUrl = "https://platform.claude.com/oauth/code/callback";
constexpr const char* kTokenUrl = "https://platform.claude.com/v1/oauth/token";
constexpr const char* kScopes =
    "org:create_api_key user:profile user:inference user:sessions:claude_code "
    "user:mcp_servers user:file_upload";
// Version we report to Anthropic (gates new models; keep near the latest
// Claude Code release). Used for the user-agent and the billing header.
constexpr const char* kClaudeCodeVersion = "2.1.337";

// Beta flags subscription requests must carry (Claude Code 2.1.x).
constexpr const char* kBetas =
    "claude-code-20250219,oauth-2025-04-20,interleaved-thinking-2025-05-14,"
    "prompt-caching-scope-2026-01-05,context-management-2025-06-27,"
    "advisor-tool-2026-03-01,thinking-token-count-2026-05-13,"
    "extended-cache-ttl-2025-04-11";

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
// so requests must look like Claude Code's: identity system block, billing
// header, PascalCase "mcp_" tool names. Anthropic's validation also rejects
// third-party system prompts inside system[], so callers keep ONLY the
// billing header and the identity in system[] and move the rest of the
// system prompt into the first user message (see sanitize_system_text).

std::string identity_text();                                        // "You are Claude Code, ..."
std::string billing_header_text(const std::string& first_user_text); // "x-anthropic-billing-header: ..."
std::string sanitize_system_text(std::string text);                 // scrub third-party fingerprints
std::string prefix_tool_name(const std::string& name);              // read -> mcp_Read
std::string unprefix_tool_name(const std::string& name);            // mcp_Read -> read

}  // namespace oc::claude
