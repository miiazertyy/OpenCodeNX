// tools_internal.hpp — pieces shared between tool files and the tests.
#pragma once
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "../nro.hpp"
#include "tool.hpp"

namespace oc {

void register_fs_tools(ToolRegistry& reg);
void register_shell_tool(ToolRegistry& reg);
void register_web_tools(ToolRegistry& reg);
void register_http_tool(ToolRegistry& reg);
void register_browser_tool(ToolRegistry& reg);
void register_session_tools(ToolRegistry& reg);
void register_other_sessions_tool(ToolRegistry& reg);
void register_automation_tool(ToolRegistry& reg);
void register_mcp_resource_tools(ToolRegistry& reg);
int64_t parse_utc(const std::string& s, bool end);
std::vector<std::string> query_terms(const std::string& q);
void register_switch_tools(ToolRegistry& reg);
void register_runner_tool(ToolRegistry& reg);
void register_console_tool(ToolRegistry& reg);
void register_sysmodules_tool(ToolRegistry& reg);
void register_homebrew_tool(ToolRegistry& reg);
void set_homebrew_root(const std::string& root);   // where apps are made (/switch; tests change it)

// edit: replace old_s by new_s using OpenCode's chain of fallback matchers.
bool apply_edit(const std::string& content, const std::string& old_s, const std::string& new_s, bool replace_all, std::string& out,
                std::string& err);

// patch: "*** Begin Patch" envelopes.
struct PatchHunk {
    std::string context;                 // text after "@@"
    std::vector<std::string> old_lines;  // context + removed
    std::vector<std::string> new_lines;  // context + added
};
struct PatchOp {
    enum Kind { Add, Update, Delete } kind;
    std::string path, move_to, content;
    std::vector<PatchHunk> hunks;
};
bool parse_patch(const std::string& text, std::vector<PatchOp>& ops, std::string& err);
bool apply_hunks(const std::string& content, const std::vector<PatchHunk>& hunks, std::string& out, std::string& err);

// webfetch: HTML to Markdown / plain text.
std::string html_to_markdown(const std::string& html, const std::string& base_url = "");
std::string html_to_text(const std::string& html);
std::string html_title(const std::string& html);

// Named web sessions (the http tool): cookies in the Netscape cookie-file
// format and headers sent with every request, kept in <data>/web-sessions so
// logins last across calls and restarts.
struct WebSession {
    std::string name;
    std::vector<std::string> cookies;
    std::vector<std::pair<std::string, std::string>> headers;
};
bool web_session_name_ok(const std::string& name);
std::string web_session_dir(const std::string& data_dir);
void web_session_load(const std::string& data_dir, WebSession& s);   // s.name set
bool web_session_save(const std::string& data_dir, const WebSession& s, std::string* err = nullptr);
std::vector<std::string> web_session_list(const std::string& data_dir);
std::mutex& web_session_lock(const std::string& name);

// Homebrew metadata from an NRO: see ../nro.hpp.

}  // namespace oc
