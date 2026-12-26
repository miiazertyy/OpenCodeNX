// other_sessions.cpp — the session tool: the user's other chats, as OpenCode's
// session tools do (search, read, rename, create, prompt, interrupt).
#include <algorithm>
#include <ctime>
#include <set>

#include "../engine.hpp"
#include "../util.hpp"
#include "../vfs.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {

// "2026-11-01" or "2026-11-01T12:00:00Z", in UTC; a date alone is its start,
// or its end with `end`. 0: not a date.
int64_t parse_utc(const std::string& s, bool end) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    int n = sscanf(s.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se);
    if (n < 3 || mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
    // Days since 1970 (the proleptic Gregorian calendar).
    int64_t yy = mo <= 2 ? y - 1 : y, era = (yy >= 0 ? yy : yy - 399) / 400;
    int64_t yoe = yy - era * 400, doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t days = era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    int64_t ms = (days * 86400 + h * 3600 + mi * 60 + se) * 1000;
    return n == 3 && end ? ms + 86400000 - 1 : ms;
}

// The words of a query: "exact phrases" stay whole, prefix* is its prefix.
std::vector<std::string> query_terms(const std::string& q) {
    std::vector<std::string> out;
    std::string cur;
    bool quoted = false;
    auto push = [&] {
        while (!quoted && !cur.empty() && cur.back() == '*') cur.pop_back();
        cur = to_lower(trim(cur));
        if (!cur.empty()) out.push_back(cur);
        cur.clear();
    };
    for (char c : q) {
        if (c == '"') { push(); quoted = !quoted; }
        else if (!quoted && isspace((unsigned char)c)) push();
        else cur += c;
    }
    push();
    return out;
}

namespace {

bool has_all(const std::string& low, const std::vector<std::string>& terms) {
    for (const auto& t : terms)
        if (low.find(t) == std::string::npos) return false;
    return true;
}

std::string snippet(const std::string& text, const std::string& low, const std::string& term) {
    size_t at = low.find(term);
    if (at == std::string::npos) at = 0;
    size_t from = at > 80 ? at - 80 : 0;
    while (from > 0 && ((unsigned char)text[from] & 0xC0) == 0x80) from--;
    std::string s = utf8_truncate(text.substr(from), 220);
    for (char& c : s)
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    return (from ? "…" : "") + s;
}

std::string session_line(const SessionSummary& s, const std::string& current) {
    std::string l = s.id + "  " + (s.title.empty() ? "(untitled)" : s.title) + "  · " + iso_time(s.updated) + " · " +
                    std::to_string(s.message_count) + " messages · " + (s.cwd.empty() ? "/" : s.cwd);
    if (!s.parent_id.empty()) l += " · subagent of " + s.parent_id;
    if (s.archived) l += " · archived";
    if (s.id == current) l += " · this session";
    return l;
}

// Whether there is such a session, from the list: asking the engine for it
// would read the whole chat into memory.
bool known(Engine& e, const std::string& id, std::string* title = nullptr) {
    if (id.empty()) return false;
    for (const auto& s : e.list_sessions(true))
        if (s.id == id) {
            if (title) *title = s.title;
            return true;
        }
    return false;
}

class SessionTool : public Tool {
public:
    std::string name() const override { return "session"; }
    std::string description() const override {
        return "The user's other sessions (chats) with you, past and running.\n"
               "- list: newest first.\n"
               "- search: titles, the user's messages and your answers holding every word of query; \"exact phrase\" and prefix* work. "
               "Read a hit with read and its message id.\n"
               "- read: messages of one session, from before a summary too. With message, those around it (or before/after it); without, the "
               "newest ones. full shows each tool call's input and output.\n"
               "- rename: gives a session a title (this one when id is left out).\n"
               "- create: a new independent session, with an optional first prompt. For when the user asks for one; the task tool is for "
               "delegating work whose result you need.\n"
               "- prompt: sends the user's instruction to another session (queue: after its current work). For when the user asks for it.\n"
               "- interrupt: stops another session's turn and its background tasks.";
    }
    Json schema() const override {
        return schema_object({{"action", schema_enum("What to do", {"list", "search", "read", "rename", "create", "prompt", "interrupt"})},
                              {"id", schema_string("The session (ses_...): read, rename, prompt, interrupt, or the one to search in")},
                              {"query", schema_string("search: the words to look for")},
                              {"message", schema_string("read: the message (msg_...) to read around")},
                              {"direction", schema_enum("read: which side of message (default around)", {"around", "before", "after"})},
                              {"full", schema_bool("read: each tool call's whole input and output")},
                              {"title", schema_string("rename, create: the title")},
                              {"prompt", schema_string("prompt, create: the text to send")},
                              {"queue", schema_bool("prompt: wait until the session's current work is done")},
                              {"directory", schema_string("create: the new session's folder; list, search: only sessions in this folder or below")},
                              {"agent", schema_string("create: the agent (default: this session's)")},
                              {"model", schema_string("create: provider/model (default: this session's)")},
                              {"subagents", schema_bool("list, search: include the subagents' sessions")},
                              {"since", schema_string("list, search: from this UTC date or time on, e.g. 2026-11-01")},
                              {"until", schema_string("list, search: up to this UTC date or time")},
                              {"limit", schema_number("How many (list 20, search 5, read 7 by default)")}},
                             {"action"});
    }
    std::string title(const Json& in) const override {
        std::string a = in["action"].str("list");
        std::string what = a == "search" ? in["query"].str() : a == "create" || a == "rename" ? in["title"].str() : in["id"].str();
        return a + (what.empty() ? "" : " " + what);
    }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext& ctx) const override {
        std::string a = in["action"].str();
        if (a != "create" && a != "prompt" && a != "interrupt") return {};
        PermissionNeed n;
        n.action = "session";
        n.resources = {a};
        n.always = {a};
        std::string t;
        if (a != "create" && ctx.engine) known(*ctx.engine, in["id"].str(), &t);
        if (t.empty()) t = in[a == "create" ? "title" : "id"].str();
        n.title = a == "create" ? "Create a session" + (t.empty() ? "" : ": " + t) : a == "prompt" ? "Send a prompt to the session " + t : "Stop the session " + t;
        n.metadata = Json::object();
        n.metadata["input"] = in;
        return {n};
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        if (!ctx.engine) return ToolResult::fail("Sessions need the engine");
        std::string a = in["action"].str();
        ToolResult r;
        if (a == "list" || a == "search") r = find(in, ctx, a == "search");
        else if (a == "read") r = read(in, ctx);
        else if (a == "rename") r = rename(in, ctx);
        else if (a == "create") r = create(in, ctx);
        else if (a == "prompt" || a == "interrupt") r = reach(in, ctx, a == "prompt");
        else return ToolResult::fail("Unknown action '" + a + "': list, search, read, rename, create, prompt or interrupt");
        if (r.title.empty()) r.title = title(in);
        return r;
    }

private:
    static ToolResult find(const Json& in, ToolContext& ctx, bool search) {
        Engine& e = *ctx.engine;
        auto terms = query_terms(in["query"].str());
        if (search && terms.empty()) return ToolResult::fail("search needs query: the words to look for");
        int limit = (int)in["limit"].integer(search ? 5 : 20);
        limit = std::max(1, std::min(limit, search ? 20 : 100));
        const std::string only = in["id"].str(), dir = in["directory"].str().empty() ? "" : resolve_path(ctx, in["directory"].str());
        const int64_t since = parse_utc(in["since"].str(), false), until = parse_utc(in["until"].str(), true);
        if ((!since && !in["since"].str().empty()) || (!until && !in["until"].str().empty()))
            return ToolResult::fail("since and until take a UTC date (2026-11-01) or time (2026-11-01T12:00:00Z)");
        e.flush_saves();
        std::vector<SessionSummary> all;
        for (auto& s : e.list_sessions(in["subagents"].boolean(search) || !only.empty())) {
            if (!only.empty() && s.id != only) continue;
            const std::string cwd = s.cwd.empty() ? "/" : s.cwd;
            if (!dir.empty() && dir != "/" && cwd != dir && !starts_with(cwd, dir + "/")) continue;
            if ((since && s.updated < since) || (until && s.created > until)) continue;
            all.push_back(std::move(s));
        }
        ToolResult r;
        r.metadata["sessions"] = (int64_t)all.size();
        if (!search) {
            for (size_t i = 0; i < all.size() && (int)i < limit; i++) r.output += session_line(all[i], ctx.session_id) + "\n";
            if (all.empty()) r.output = "No sessions match.";
            else if ((int)all.size() > limit) r.output += "(" + std::to_string(all.size() - (size_t)limit) + " more: raise limit, or narrow with since, until or directory)\n";
            return r;
        }
        // The words that can be looked for in a session's file as it is
        // written there (JSON): a file without them isn't read any further.
        std::vector<std::string> plain;
        for (const auto& t : terms) {
            std::string w;
            for (char c : t + " ") {
                if (isalnum((unsigned char)c)) w += c;
                else { if (w.size() > 1) plain.push_back(w); w.clear(); }
            }
        }
        const int64_t end = now_ms() + 25000;
        int found = 0;
        size_t looked = 0;
        for (const auto& s : all) {
            if (found >= limit || ctx.cancelled() || now_ms() > end) break;
            looked++;
            if (ctx.update && looked % 10 == 0) ctx.update("search " + in["query"].str(), Json::object().set("looked", (int64_t)looked));
            const bool in_title = has_all(to_lower(s.title), terms);
            std::string hits;
            if (e.sessions_store().mentions(s.id, plain)) {
                SessionInfo full;
                SessionStore::Lean lean{32 * 1024, (size_t)4 << 20};
                if (e.sessions_store().load(s.id, full, nullptr, &lean)) {
                    int here = 0;
                    for (auto m = full.messages.rbegin(); m != full.messages.rend() && here < 3 && found + here < limit; ++m) {
                        if (m->synthetic || (since && m->created < since) || (until && m->created > until)) continue;
                        std::string text = m->plain_text(), low = to_lower(text);
                        if (!has_all(low, terms)) continue;
                        hits += "  [" + m->id + "] " + m->role + " · " + iso_time(m->created) + ": " + snippet(text, low, terms[0]) + "\n";
                        here++;
                    }
                    found += here;
                }
            }
            if (hits.empty() && !in_title) continue;
            if (hits.empty()) found++;
            r.output += session_line(s, ctx.session_id) + "\n" + hits;
        }
        if (r.output.empty()) r.output = "Nothing found in " + std::to_string(looked) + " sessions.";
        if (looked < all.size()) r.output += "(" + std::to_string(all.size() - looked) + " older sessions left to search: raise limit, or use until)\n";
        r.metadata["found"] = found;
        return r;
    }

    static ToolResult read(const Json& in, ToolContext& ctx) {
        Engine& e = *ctx.engine;
        const std::string id = in["id"].str(), anchor = in["message"].str(), dir = in["direction"].str("around");
        std::string title;
        if (!known(e, id, &title)) return ToolResult::fail("Unknown session '" + id + "'. The list action shows them.");
        e.flush_saves();
        std::vector<std::string> ids;
        std::string err;
        if (!e.sessions_store().message_ids(id, ids, &err)) return ToolResult::fail("Reading the session failed: " + err);
        const int64_t n = (int64_t)ids.size(), limit = std::max<int64_t>(1, std::min<int64_t>(in["limit"].integer(7), 50));
        int64_t from = 0, to = n;
        if (anchor.empty()) {
            if (dir == "after") to = std::min(n, limit);
            else from = std::max<int64_t>(0, n - limit);
        } else {
            int64_t at = std::find(ids.begin(), ids.end(), anchor) - ids.begin();
            if (at == n) return ToolResult::fail("The session has no message " + anchor);
            if (dir == "before") { to = at; from = std::max<int64_t>(0, at - limit); }
            else if (dir == "after") { from = at + 1; to = std::min(n, from + limit); }
            else { from = std::max<int64_t>(0, at - limit / 2); to = std::min(n, from + limit); from = std::max<int64_t>(0, to - limit); }
        }
        std::vector<MessageInfo> msgs;
        if (from < to && !e.sessions_store().load_messages(id, std::set<std::string>(ids.begin() + from, ids.begin() + to), msgs, &err))
            return ToolResult::fail("Reading the session failed: " + err);
        const bool full = in["full"].boolean();
        std::string out = "Session " + id + " · " + title + " · messages " + std::to_string(from + (from < to)) + "-" + std::to_string(to) + " of " + std::to_string(n) + "\n";
        for (const auto& m : msgs) {
            if (m.synthetic && !full) continue;
            out += "\n[" + m.id + "] " + m.role + (m.role == "assistant" && !m.model.empty() ? " (" + m.model + ")" : "") + " · " + iso_time(m.created) +
                   (m.summary ? " · a summary of what came before" : "") + "\n";
            for (const auto& p : m.parts) {
                if (p.type == "text" && (!p.synthetic || full)) out += trim(p.text) + "\n";
                else if (p.type == "file") out += "(file " + (p.path.empty() ? p.mime : p.path) + ")\n";
                else if (p.type == "tool" || p.type == "shell") {
                    out += "- " + (p.tool.empty() ? p.type : p.tool) + ": " + (p.state.title.empty() ? utf8_truncate(p.state.input.dump(), 160) : p.state.title) + " (" + p.state.status + ")\n";
                    if (full) out += "  input: " + p.state.input.dump() + "\n" + (p.state.error.empty() ? p.state.output : "error: " + p.state.error) + "\n";
                }
            }
            if (!m.error.empty()) out += "(ended with an error: " + m.error + ")\n";
        }
        if (from > 0) out += "\nOlder: message " + ids[(size_t)from] + ", direction before.";
        if (to < n && to > 0) out += "\nNewer: message " + ids[(size_t)to - 1] + ", direction after.";
        ToolResult r;
        bool cut = false;
        r.output = truncate_output(out, (size_t)e.config().tool_max_bytes, (size_t)e.config().tool_max_lines, e.tool_output_path(ctx.call_id), &cut);
        r.title = "read " + title;
        r.metadata["session_id"] = id;
        r.metadata["truncated"] = cut;
        return r;
    }

    static ToolResult rename(const Json& in, ToolContext& ctx) {
        std::string id = in["id"].str(ctx.session_id), t = trim(in["title"].str());
        if (id.empty()) id = ctx.session_id;
        if (t.empty()) return ToolResult::fail("rename needs title");
        if (!known(*ctx.engine, id) || !ctx.engine->rename_session(id, utf8_truncate(t, 200))) return ToolResult::fail("Unknown session '" + id + "'");
        ToolResult r;
        r.output = "Renamed " + id + " to \"" + t + "\".";
        r.metadata["session_id"] = id;
        return r;
    }

    // Subagents work for their session alone.
    static bool from_subagent(ToolContext& ctx) { return ctx.engine->root_session(ctx.session_id) != ctx.session_id; }

    static std::string signed_prompt(const std::string& text, ToolContext& ctx) {
        std::string title;
        ctx.engine->with_session(ctx.session_id, [&](const SessionInfo& s) { title = s.title; });
        return "[From the session " + (title.empty() ? ctx.session_id : "\"" + title + "\" (" + ctx.session_id + ")") + ": answer here as usual]\n\n" + text;
    }

    static ToolResult create(const Json& in, ToolContext& ctx) {
        Engine& e = *ctx.engine;
        if (from_subagent(ctx)) return ToolResult::fail("Subagents work inside their own session: put the result in your final answer.");
        std::string agent, model, err, dir = resolve_path(ctx, in["directory"].str("."));
        e.with_session(ctx.session_id, [&](const SessionInfo& s) { agent = s.agent; model = s.model; });
        if (!in["agent"].str().empty()) agent = in["agent"].str();
        const AgentInfo* a = e.agents().get(agent);
        if (!a || a->disabled || a->hidden || a->mode == "subagent") return ToolResult::fail("The agent '" + agent + "' runs no session of its own");
        if (!vfs::is_dir(dir)) return ToolResult::fail("Not a folder: " + dir);
        if (!in["model"].str().empty()) {
            const ProviderInfo* p;
            ModelInfo m;
            model = in["model"].str();
            if (!e.config().resolve_model(model, p, m)) return ToolResult::fail("Unknown model '" + model + "'");
        }
        std::string id = e.create_session("", trim(in["title"].str()), agent);
        if (id.empty()) return ToolResult::fail("The session wasn't created");
        if (!model.empty()) e.set_session_model(id, model);
        e.set_session_cwd(id, dir);
        ToolResult r;
        r.output = "Created the session " + id + " in " + dir + ".";
        r.metadata["session_id"] = id;
        if (!trim(in["prompt"].str()).empty()) {
            PromptInput p;
            p.session_id = id;
            p.text = signed_prompt(in["prompt"].str(), ctx);
            if (!e.prompt(p, &err)) return ToolResult::fail(r.output + " Its first prompt wasn't sent: " + err);
            r.output += " It is working on the prompt; read shows its answer.";
        }
        return r;
    }

    static ToolResult reach(const Json& in, ToolContext& ctx, bool prompt) {
        Engine& e = *ctx.engine;
        const std::string id = in["id"].str();
        if (from_subagent(ctx)) return ToolResult::fail("Subagents work inside their own session: put the result in your final answer.");
        if (!known(e, id)) return ToolResult::fail("Unknown session '" + id + "'. The list action shows them.");
        if (id == ctx.session_id) return ToolResult::fail("That is this session.");
        ToolResult r;
        r.metadata["session_id"] = id;
        if (!prompt) {
            bool was = e.busy(id);
            e.abort(id);
            int tasks = 0;
            for (const auto& t : e.tasks(id))
                if (t.status == "running" && e.cancel_task(t.id)) tasks++;
            r.output = was || tasks ? "Stopped " + id + (tasks ? " and " + std::to_string(tasks) + " background task(s)" : "") + "." : id + " wasn't working.";
            return r;
        }
        if (trim(in["prompt"].str()).empty()) return ToolResult::fail("prompt needs the text to send");
        PromptInput p;
        p.session_id = id;
        p.text = signed_prompt(in["prompt"].str(), ctx);
        const bool busy = e.busy(id);
        p.steer = busy && !in["queue"].boolean();
        std::string err;
        if (!e.prompt(p, &err)) return ToolResult::fail("The prompt wasn't sent: " + err);
        r.output = !busy ? "Sent to " + id + "; it is working on it. read shows its answer."
                 : p.steer ? "Sent to " + id + ": it joins the running turn at its next step."
                           : "Queued in " + id + ": it runs when the current turn ends.";
        return r;
    }
};

}  // namespace

void register_other_sessions_tool(ToolRegistry& reg) { reg.add(std::make_unique<SessionTool>()); }

}  // namespace oc
