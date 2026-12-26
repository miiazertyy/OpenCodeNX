// api_v2.cpp — OpenCode's /api routes and V2 events, translated from the
// engine's own data (see api_v2.hpp).
#include "server/api_v2.hpp"

#include <algorithm>
#include <cctype>

#include "core/engine.hpp"
#include "core/nxsh.hpp"
#include "core/nxsh_git.hpp"
#include "core/session.hpp"
#include "core/util.hpp"
#include "core/variant.hpp"
#include "core/vfs.hpp"

#ifndef APP_VERSION
#define APP_VERSION "0.0.0-dev"
#endif

namespace oc {
namespace apiv2 {

const char* const kProtocol = "2.4.5";

std::string version() {
    std::string v = APP_VERSION, meta;
    for (char c : v) meta += isalnum((unsigned char)c) || c == '.' || c == '-' ? c : '-';
    return std::string(kProtocol) + "+opencodenx." + meta;
}

namespace {

constexpr size_t kMessagesPage = 50;   // OpenCode's DefaultMessagesLimit
constexpr size_t kSessionsPage = 50;

std::string url_decode(const std::string& v) {
    std::string out;
    for (size_t i = 0; i < v.size(); i++) {
        if (v[i] == '%' && i + 2 < v.size() && isxdigit((unsigned char)v[i + 1]) && isxdigit((unsigned char)v[i + 2])) {
            out += (char)strtol(v.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else if (v[i] == '+') {
            out += ' ';
        } else {
            out += v[i];
        }
    }
    return out;
}

std::string b64url(const std::string& s) {
    std::string b = base64_encode(s);
    while (!b.empty() && b.back() == '=') b.pop_back();
    for (char& c : b) c = c == '+' ? '-' : c == '/' ? '_' : c;
    return b;
}

std::string unb64url(std::string s) {
    for (char& c : s) c = c == '-' ? '+' : c == '_' ? '/' : c;
    while (s.size() % 4) s += '=';
    return base64_decode(s);
}

// A stable project id for a folder (OpenCode's are the repository's first
// commit or "global"; the console has no such thing for most folders).
std::string project_id(const std::string& dir) {
    if (dir.empty() || dir == "/") return "global";
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : dir) { h ^= c; h *= 1099511628211ULL; }
    char buf[32];
    snprintf(buf, sizeof buf, "prj_%016llx", (unsigned long long)h);
    return buf;
}

std::string dir_of(const std::string& cwd) { return cwd.empty() ? "/" : cwd; }

Json location(const std::string& dir) { return Json::object().set("directory", dir_of(dir)); }

Json model_ref(const std::string& model, const std::string& variant = "") {
    size_t slash = model.find('/');
    if (model.empty() || slash == std::string::npos || slash == 0 || slash + 1 >= model.size()) return Json();
    Json r = Json::object();
    r["id"] = model.substr(slash + 1);
    r["providerID"] = model.substr(0, slash);
    if (!variant.empty() && variant != "default") r["variant"] = variant;
    return r;
}

std::string model_of(const Json& ref) {
    std::string p = ref["providerID"].str(), id = ref["id"].str();
    return p.empty() || id.empty() ? "" : p + "/" + id;
}

Json tokens(const llm::Usage& u) {
    Json t = Json::object();
    t["input"] = (double)std::max<int64_t>(0, u.input - u.cache_read - u.cache_write);
    t["output"] = (double)std::max<int64_t>(0, u.output - u.reasoning);
    t["reasoning"] = (double)u.reasoning;
    t["cache"] = Json::object().set("read", (double)u.cache_read).set("write", (double)u.cache_write);
    return t;
}

Json tokens_from(const Json& j) {   // the engine's usage JSON
    llm::Usage u;
    u.input = j["input"].integer();
    u.output = j["output"].integer();
    u.reasoning = j["reasoning"].integer();
    u.cache_read = j["cache_read"].integer();
    u.cache_write = j["cache_write"].integer();
    return tokens(u);
}

Json error(const std::string& type, const std::string& message) {
    return Json::object().set("type", type).set("message", message.empty() ? type : message);
}

std::string finish_of(const std::string& f) {
    if (f == "stop" || f == "end_turn") return "stop";
    if (f == "length" || f == "max_tokens") return "length";
    if (f == "tool_calls" || f == "tool-calls" || f == "tool_use") return "tool-calls";
    if (f == "content_filter" || f == "content-filter") return "content-filter";
    if (f == "error") return "error";
    return "unknown";
}

struct Basic {
    std::string id, title, parent, agent, model, cwd;
    int64_t created = 0, updated = 0, archived = 0;
    double cost = 0;
    llm::Usage tokens;
};

Json session_info(const Basic& s, bool busy) {
    Json j = Json::object();
    j["id"] = s.id;
    if (!s.parent.empty()) j["parentID"] = s.parent;
    j["projectID"] = project_id(s.cwd);
    if (!s.agent.empty()) j["agent"] = s.agent;
    Json mr = model_ref(s.model);
    if (!mr.is_null()) j["model"] = mr;
    j["cost"] = s.cost;
    j["tokens"] = tokens(s.tokens);
    Json t = Json::object();
    t["created"] = (double)s.created;
    t["updated"] = (double)std::max(s.created, s.updated);
    if (busy) t["busy"] = (double)std::max(s.created, s.updated);
    if (s.archived) t["archived"] = (double)s.archived;
    j["time"] = t;
    if (!s.title.empty()) j["title"] = s.title;
    j["location"] = location(s.cwd);
    return j;
}

Basic basic(const SessionSummary& s) {
    Basic b;
    b.id = s.id;
    b.title = s.title;
    b.parent = s.parent_id;
    b.agent = s.agent;
    b.model = s.model;
    b.cwd = s.cwd;
    b.created = s.created;
    b.updated = s.updated;
    b.archived = s.archived;
    b.cost = s.cost;
    return b;
}

Basic basic(const SessionInfo& s) {
    Basic b;
    b.id = s.id;
    b.title = s.title;
    b.parent = s.parent_id;
    b.agent = s.agent;
    b.model = s.model;
    b.cwd = s.cwd;
    b.created = s.created;
    b.updated = s.updated;
    b.archived = s.archived;
    b.cost = s.cost;
    b.tokens = s.tokens;
    return b;
}

bool has_session(Engine& e, const std::string& id, Json* info = nullptr) {
    bool ok = false;
    bool busy = e.busy(id);
    e.with_session(id, [&](const SessionInfo& s) {
        ok = true;
        if (info) *info = session_info(basic(s), busy);
    });
    return ok;
}

// ── Messages ──

bool valid_b64(const std::string& s) {
    if (s.empty() || s.size() % 4) return false;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i];
        if (isalnum((unsigned char)c) || c == '+' || c == '/') continue;
        if (c == '=' && i + 2 >= s.size()) continue;
        return false;
    }
    return true;
}

Json tool_state(const Part& p) {
    const ToolState& st = p.state;
    Json input = st.input.is_object() ? st.input : Json::object();
    Json s = Json::object();
    if (st.status == "pending") {
        s["status"] = "streaming";
        s["input"] = st.raw_input.empty() && st.input.is_object() ? st.input.dump() : st.raw_input;
    } else if (st.status == "running") {
        s["status"] = "running";
        s["input"] = input;
        s["metadata"] = st.metadata.is_object() ? st.metadata : Json::object();
    } else if (st.status == "error") {
        s["status"] = "error";
        s["input"] = input;
        s["error"] = error("ToolError", st.error.empty() ? st.output : st.error);
        if (st.metadata.is_object()) s["metadata"] = st.metadata;
    } else {
        s["status"] = "completed";
        s["input"] = input;
        Json c = Json::array();
        c.push_back(Json::object().set("type", "text").set("text", st.output));
        s["content"] = c;
        if (st.metadata.is_object()) s["metadata"] = st.metadata;
    }
    return s;
}

Json tool_content(const Part& p, int64_t created) {
    Json c = Json::object();
    c["type"] = "tool";
    c["id"] = p.call_id.empty() ? p.id : p.call_id;
    c["name"] = p.tool;
    c["executed"] = true;
    c["state"] = tool_state(p);
    Json t = Json::object();
    t["created"] = (double)(p.state.start ? p.state.start : p.time_start ? p.time_start : created);
    if (p.state.start && p.state.status != "pending") t["ran"] = (double)p.state.start;
    if (p.state.end && (p.state.status == "completed" || p.state.status == "error")) t["completed"] = (double)p.state.end;
    c["time"] = t;
    return c;
}

// One engine message as OpenCode's (zero or one of them; a compaction
// summary and empty messages are left out).
bool message_v2(const MessageInfo& m, Json& out) {
    out = Json::object();
    out["id"] = m.id;
    if (m.role == "user") {
        std::string text;
        Json files = Json::array();
        for (const auto& p : m.parts) {
            if (p.type == "text" && !p.synthetic) text += (text.empty() ? "" : "\n") + p.text;
            else if (p.type == "shell") text += (text.empty() ? "!" : "\n!") + p.text;
            else if (p.type == "file" && !p.mime.empty() && valid_b64(p.data)) {
                Json f = Json::object();
                f["data"] = p.data;
                f["mime"] = p.mime;
                f["source"] = Json::object().set("type", "inline");
                if (!p.path.empty()) f["name"] = vfs::basename(p.path);
                files.push_back(f);
            }
        }
        if (m.synthetic || (text.empty() && files.empty())) {
            std::string st;
            for (const auto& p : m.parts)
                if (p.type == "text") st += (st.empty() ? "" : "\n") + p.text;
            if (st.empty()) return false;
            out["time"] = Json::object().set("created", (double)m.created);
            out["text"] = st;
            out["type"] = "synthetic";
            return true;
        }
        out["time"] = Json::object().set("created", (double)m.created);
        out["text"] = text;
        if (!files.empty()) out["files"] = files;
        out["type"] = "user";
        return true;
    }
    if (m.role != "assistant" || m.summary) return false;
    Json t = Json::object();
    t["created"] = (double)m.created;
    if (m.completed) t["completed"] = (double)m.completed;
    out["time"] = t;
    out["type"] = "assistant";
    out["agent"] = m.agent.empty() ? "build" : m.agent;
    Json mr = model_ref(m.model, m.variant);
    out["model"] = mr.is_null() ? Json::object().set("id", "unknown").set("providerID", "unknown") : mr;
    Json content = Json::array();
    for (const auto& p : m.parts) {
        if (p.synthetic) continue;
        if (p.type == "text") {
            if (!p.text.empty()) content.push_back(Json::object().set("type", "text").set("text", p.text));
        } else if (p.type == "reasoning") {
            if (p.text.empty()) continue;
            Json r = Json::object().set("type", "reasoning").set("text", p.text);
            if (p.time_start) {
                Json rt = Json::object().set("created", (double)p.time_start);
                if (p.time_end) rt["completed"] = (double)p.time_end;
                r["time"] = rt;
            }
            content.push_back(r);
        } else if (p.type == "tool") {
            content.push_back(tool_content(p, m.created));
        }
    }
    out["content"] = content;
    if (!m.finish.empty() && m.finish != "aborted") out["finish"] = finish_of(m.finish);
    if (!m.finish.empty()) out["rawFinish"] = m.finish;
    out["cost"] = m.cost;
    out["tokens"] = tokens(m.tokens);
    if (!m.error.empty() && m.error != "Aborted") out["error"] = error("ProviderError", m.error);
    return true;
}

// What a turn ended with, as OpenCode's "idle" message after its last step.
Json idle_v2(const MessageInfo& last) {
    Json j = Json::object();
    j["id"] = "msg_idle_" + (starts_with(last.id, "msg_") ? last.id.substr(4) : last.id);
    j["time"] = Json::object().set("created", (double)(last.completed ? last.completed : last.created));
    j["type"] = "idle";
    bool interrupted = last.finish == "aborted" || last.error == "Aborted";
    bool failed = !interrupted && (!last.error.empty() || last.finish == "error");
    j["outcome"] = interrupted ? "interrupted" : failed ? "failed" : "succeeded";
    if (failed) j["error"] = error("ProviderError", last.error.empty() ? "The turn failed" : last.error);
    return j;
}

std::vector<Json> messages_v2(const SessionInfo& s, bool busy) {
    std::vector<Json> out;
    const MessageInfo* last_asst = nullptr;
    for (size_t i = 0; i < s.messages.size(); i++) {
        const MessageInfo& m = s.messages[i];
        if (m.role == "user" && last_asst && !m.synthetic) {
            out.push_back(idle_v2(*last_asst));
            last_asst = nullptr;
        }
        Json j;
        if (message_v2(m, j)) out.push_back(j);
        if (m.role == "assistant" && !m.summary) last_asst = &m;
    }
    if (last_asst && !busy && last_asst->completed) out.push_back(idle_v2(*last_asst));
    return out;
}

Json page(const std::vector<Json>& all, const Query& q, size_t def_limit, std::string* err) {
    std::string order = q.get("order"), cursor = q.get("cursor"), dir;
    std::string from;
    if (!cursor.empty()) {
        if (!order.empty()) { *err = "Cursor cannot be combined with order"; return Json(); }
        Json c = Json::parse_or(unb64url(cursor));
        from = c["id"].str();
        order = c["order"].str();
        dir = c["direction"].str();
        if (from.empty() || (order != "asc" && order != "desc") || (dir != "next" && dir != "previous")) {
            *err = "Invalid cursor";
            return Json();
        }
    }
    if (order.empty()) order = "desc";
    if (order != "asc" && order != "desc") { *err = "order must be asc or desc"; return Json(); }
    size_t limit = def_limit;
    if (q.has("limit")) {
        long l = strtol(q.get("limit").c_str(), nullptr, 10);
        if (l < 1 || l > 200) { *err = "limit must be between 1 and 200"; return Json(); }
        limit = (size_t)l;
    }
    std::vector<const Json*> seq;
    for (const auto& j : all) seq.push_back(&j);
    if (order == "desc") std::reverse(seq.begin(), seq.end());
    std::vector<const Json*> got;
    if (from.empty()) {
        for (size_t i = 0; i < seq.size() && got.size() < limit; i++) got.push_back(seq[i]);
    } else {
        size_t at = 0;
        while (at < seq.size() && (*seq[at])["id"].str() != from) at++;
        if (at < seq.size()) {
            if (dir == "next") {
                for (size_t i = at + 1; i < seq.size() && got.size() < limit; i++) got.push_back(seq[i]);
            } else {
                size_t start = at >= limit ? at - limit : 0;
                for (size_t i = start; i < at; i++) got.push_back(seq[i]);
            }
        }
    }
    Json data = Json::array();
    for (const Json* j : got) data.push_back(*j);
    Json cur = Json::object();
    auto enc = [&](const Json& m, const char* d) {
        return b64url(Json::object().set("id", m["id"].str()).set("order", order).set("direction", d).dump());
    };
    if (!got.empty()) {
        cur["previous"] = enc(*got.front(), "previous");
        cur["next"] = enc(*got.back(), "next");
    }
    return Json::object().set("data", data).set("cursor", cur);
}

// ── Models, agents ──

Json model_info(const ProviderInfo& p, const ModelInfo& mi) {
    Json j = Json::object();
    j["id"] = mi.id;
    j["modelID"] = mi.id;
    j["providerID"] = p.id;
    j["name"] = mi.name.empty() ? mi.id : mi.name;
    Json input = Json::array();
    input.push_back("text");
    if (mi.images) input.push_back("image");
    Json output = Json::array();
    output.push_back("text");
    j["capabilities"] = Json::object().set("tools", mi.tools).set("input", input).set("output", output);
    Json vs = Json::array();
    for (const auto& v : model_variants(p, mi)) vs.push_back(Json::object().set("id", v.id));
    j["variants"] = vs;
    j["time"] = Json::object().set("released", 0.0);
    Json cost = Json::array();
    cost.push_back(Json::object()
                       .set("input", mi.cost_input)
                       .set("output", mi.cost_output)
                       .set("cache", Json::object().set("read", mi.cost_cache_read).set("write", mi.cost_cache_write)));
    j["cost"] = cost;
    std::string st = mi.status == "alpha" || mi.status == "beta" || mi.status == "deprecated" ? mi.status : "active";
    j["status"] = st;
    j["enabled"] = true;
    j["limit"] = Json::object().set("context", (double)mi.context).set("output", (double)mi.output);
    return j;
}

// The models usable now (a key, a sign-in or free), as the model picker
// offers them.
std::vector<Json> usable_models(Engine& e, std::vector<Json>* providers = nullptr) {
    std::vector<Json> out;
    const Config& c = e.config();
    for (const auto& p : c.providers) {
        if (!p.supported()) continue;
        bool any = false;
        for (const auto& mi : p.models) {
            if (mi.api == "none" || !c.listed(mi) || !p.usable(mi)) continue;
            out.push_back(model_info(p, mi));
            any = true;
        }
        if (any && providers) {
            Json pj = Json::object();
            pj["id"] = p.id;
            pj["name"] = p.name.empty() ? p.id : p.name;
            pj["activation"] = "enabled";
            pj["package"] = p.api == "anthropic" ? "@ai-sdk/anthropic" : "@ai-sdk/openai-compatible";
            providers->push_back(pj);
        }
    }
    return out;
}

Json agent_info(const AgentInfo& a) {
    Json j = Json::object();
    j["id"] = a.name;
    j["name"] = a.name;
    Json mr = model_ref(a.model);
    if (!mr.is_null()) j["model"] = mr;
    j["request"] = Json::object().set("settings", Json::object()).set("headers", Json::object()).set("body", Json::object());
    if (!a.description.empty()) j["description"] = a.description;
    j["mode"] = a.mode == "subagent" || a.mode == "all" ? a.mode : "primary";
    j["hidden"] = a.hidden;
    if (!a.color.empty()) j["color"] = a.color;
    if (a.steps > 0) j["steps"] = a.steps;
    j["permissions"] = Json::array();
    return j;
}

// ── Permissions, forms ──

Json permission_v2(const Json& r) {   // PermissionRequest::to_json()
    Json j = Json::object();
    j["id"] = r["id"].str();
    j["sessionID"] = r["sessionID"].str();
    j["action"] = r["permission"].str();
    Json res = Json::array();
    for (const auto& x : r["patterns"].elements()) res.push_back(x.str());
    j["resources"] = res;
    if (r["always"].is_array() && !r["always"].empty()) {
        Json save = Json::array();
        for (const auto& x : r["always"].elements()) save.push_back(x.str());
        j["save"] = save;
    }
    if (r["metadata"].is_object()) j["metadata"] = r["metadata"];
    if (!r["callID"].str().empty() && !r["messageID"].str().empty())
        j["source"] = Json::object().set("type", "tool").set("messageID", r["messageID"].str()).set("id", r["callID"].str());
    if (!r["title"].str().empty()) j["message"] = r["title"].str();
    return j;
}

}  // namespace

Query parse_query(const std::string& raw) {
    Query q;
    for (const auto& kv : split(raw, '&', false)) {
        if (kv.empty()) continue;
        size_t eq = kv.find('=');
        std::string k = url_decode(kv.substr(0, eq));
        q.kv[k] = eq == std::string::npos ? "" : url_decode(kv.substr(eq + 1));
    }
    return q;
}

Json form_of(const Json& qr) {
    Json f = Json::object();
    f["id"] = "frm_" + qr["id"].str();
    f["sessionID"] = qr["sessionID"].str();
    const Json& qs = qr["questions"];
    std::string title = qs.size() == 1 ? qs[0]["header"].str(qs[0]["question"].str()) : "Questions";
    f["title"] = title.empty() ? "Question" : title;
    Json fields = Json::array();
    for (size_t i = 0; i < qs.size(); i++) {
        const Json& q = qs[i];
        Json opts = Json::array();
        for (const auto& o : q["options"].elements()) {
            Json oj = Json::object().set("value", o["label"].str()).set("label", o["label"].str());
            if (!o["description"].str().empty()) oj["description"] = o["description"].str();
            opts.push_back(oj);
        }
        Json fj = Json::object();
        fj["key"] = "q" + std::to_string(i);
        fj["title"] = q["header"].str(q["question"].str());
        if (!q["question"].str().empty()) fj["description"] = q["question"].str();
        fj["required"] = true;
        if (q["multiple"].boolean() && !opts.empty()) {
            fj["type"] = "multiselect";
            fj["options"] = opts;
            fj["custom"] = true;
        } else {
            fj["type"] = "string";
            if (!opts.empty()) fj["options"] = opts;
            fj["custom"] = true;
        }
        fields.push_back(fj);
    }
    f["fields"] = fields;
    return f;
}

Json answers_of(const Json& qs, const Json& answer) {
    Json out = Json::array();
    for (size_t i = 0; i < qs.size(); i++) {
        const Json& v = answer["q" + std::to_string(i)];
        Json one = Json::array();
        if (v.is_array()) {
            for (const auto& x : v.elements())
                if (x.is_string() && !x.str().empty()) one.push_back(x.str());
        } else if (v.is_string()) {
            if (!v.str().empty()) one.push_back(v.str());
        } else if (v.is_bool()) {
            one.push_back(v.boolean() ? "true" : "false");
        } else if (v.is_number()) {
            one.push_back(Json(v.number()).dump());
        }
        out.push_back(one);
    }
    return out;
}

namespace {

Json not_found(const std::string& tag, const std::string& field, const std::string& id, const std::string& what) {
    Json j = Json::object().set("_tag", tag);
    if (!field.empty()) j[field] = id;
    j["message"] = what;
    return j;
}

Json invalid(const std::string& msg, const std::string& field = "") {
    Json j = Json::object().set("_tag", "InvalidRequestError").set("message", msg);
    if (!field.empty()) j["field"] = field;
    return j;
}

void put(Reply& r, int status, const Json& j) {
    r.status = status;
    r.body = j.dump();
}

void none(Reply& r) {
    r.status = 204;
    r.body.clear();
}

std::string query_dir(const Query& q, Engine& e) {
    std::string d = q.get("location[directory]");
    if (d.empty()) d = q.get("directory");
    if (d.empty()) d = e.workspace();
    return dir_of(d);
}

constexpr size_t kPatchBytes = 1u << 20;   // of patches in one answer

// OpenCode's FileDiff.Info. A patch that is too long stays out ("more").
Json file_diff(const std::string& dir, std::string path, const std::string& patch, size_t added, size_t removed,
               const std::string& status, size_t& budget) {
    std::string base = dir == "/" ? dir : dir + "/";
    if (path.size() > base.size() && starts_with(path, base)) path = path.substr(base.size());
    bool fits = patch.size() <= 256u * 1024 && patch.size() <= budget;
    if (fits) budget -= patch.size();
    Json j = Json::object();
    j["file"] = path;
    j["patch"] = fits ? patch : std::string();
    j["additions"] = (double)added;
    j["deletions"] = (double)removed;
    j["status"] = status;
    if (!fits) j["more"] = true;
    return j;
}

const char* git_status(char c) { return c == 'A' ? "added" : c == 'D' ? "deleted" : "modified"; }

std::string inbox_id(const PromptInput& p) {
    if (starts_with(p.message_id, "msg_")) return p.message_id;
    return "msg_" + (starts_with(p.queue_id, "que_") ? p.queue_id.substr(4) : p.queue_id) + "_q";
}

Json inbox_user(const std::string& sid, const std::string& id, int64_t created, const std::string& text, const Json& files,
                const std::string& delivery) {
    Json payload = Json::object().set("text", text);
    if (files.is_array() && !files.empty()) payload["files"] = files;
    Json j = Json::object();
    j["id"] = id;
    j["sessionID"] = sid;
    j["time"] = Json::object().set("created", (double)created);
    j["type"] = "user";
    j["payload"] = payload;
    j["delivery"] = delivery;
    return j;
}

// Folders the console has worked in: the sessions', the open one, the
// recent ones.
std::vector<std::string> known_dirs(Engine& e) {
    std::vector<std::string> out;
    auto add = [&](const std::string& d) {
        std::string x = dir_of(d);
        if (std::find(out.begin(), out.end(), x) == out.end()) out.push_back(x);
    };
    add(e.workspace());
    for (const auto& d : e.config().recent_folders) add(d);
    for (const auto& s : e.list_sessions(true)) add(s.cwd);
    return out;
}

Json project_json(Engine& e, const std::string& dir, int64_t updated) {
    Json j = Json::object();
    j["id"] = project_id(dir);
    j["canonical"] = dir;
    if (vfs::is_dir(vfs::join(dir, ".git"))) j["vcs"] = "git";
    std::string name = dir == "/" ? "" : vfs::basename(dir);
    if (!name.empty()) j["name"] = name;
    Json t = Json::object();
    t["created"] = (double)std::max<int64_t>(0, updated);
    t["updated"] = (double)std::max<int64_t>(0, updated);
    t["active"] = (double)std::max<int64_t>(0, updated);
    j["time"] = t;
    j["sandboxes"] = Json::array();
    (void)e;
    return j;
}

bool session_route(Engine& e, const std::string& m, const std::vector<std::string>& parts, const Query& q, const Json& body,
                   Reply& out) {
    // parts: "session", ...
    if (parts.size() == 1 && m == "GET") {
        std::string search = to_lower(q.get("search")), parent = q.get("parentID"), dir = q.get("directory"),
                    project = q.get("project"), cursor = q.get("cursor"), order = q.get("order"), archived;
        size_t offset = 0, limit = kSessionsPage;
        if (!cursor.empty()) {
            Json c = Json::parse_or(unb64url(cursor));
            if (!c.is_object()) { put(out, 400, invalid("Invalid cursor", "cursor")); return true; }
            offset = (size_t)std::max<int64_t>(0, c["offset"].integer());
            limit = (size_t)std::max<int64_t>(1, c["limit"].integer(kSessionsPage));
            order = c["order"].str();
            search = c["search"].str();
            parent = c["parentID"].str();
            dir = c["directory"].str();
            project = c["project"].str();
            archived = c["archived"].str();
        } else if (q.has("limit")) {
            long l = strtol(q.get("limit").c_str(), nullptr, 10);
            if (l < 1) { put(out, 400, invalid("limit must be a positive number", "limit")); return true; }
            limit = (size_t)l;
        }
        if (cursor.empty() && q.has("archived")) archived = q.get("archived");
        std::vector<SessionSummary> all = e.list_sessions(true);
        if (order == "asc") std::reverse(all.begin(), all.end());
        std::vector<std::string> busy = e.busy_ids();
        std::vector<const SessionSummary*> keep;
        for (const auto& s : all) {
            if (parent == "null" && !s.parent_id.empty()) continue;
            if (!archived.empty() && (s.archived != 0) != (archived == "true")) continue;
            if (!parent.empty() && parent != "null" && s.parent_id != parent) continue;
            if (!dir.empty() && dir_of(s.cwd) != dir) continue;
            if (!project.empty() && project_id(s.cwd) != project) continue;
            if (!search.empty() && to_lower(s.title).find(search) == std::string::npos) continue;
            keep.push_back(&s);
        }
        Json data = Json::array();
        for (size_t i = offset; i < keep.size() && i < offset + limit; i++)
            data.push_back(session_info(basic(*keep[i]), std::find(busy.begin(), busy.end(), keep[i]->id) != busy.end()));
        Json cur = Json::object();
        auto enc = [&](size_t off) {
            return b64url(Json::object()
                              .set("offset", (double)off)
                              .set("limit", (double)limit)
                              .set("order", order)
                              .set("search", search)
                              .set("parentID", parent)
                              .set("directory", dir)
                              .set("project", project)
                              .set("archived", archived)
                              .dump());
        };
        if (offset > 0) cur["previous"] = enc(offset > limit ? offset - limit : 0);
        if (offset + limit < keep.size()) cur["next"] = enc(offset + limit);
        put(out, 200, Json::object().set("data", data).set("cursor", cur));
        return true;
    }
    if (parts.size() == 1 && m == "POST") {
        std::string parent = body["parentID"].str();
        if (!parent.empty() && !e.has_session(parent)) {
            put(out, 404, not_found("SessionNotFoundError", "sessionID", parent, "Session not found: " + parent));
            return true;
        }
        std::string agent = body["agent"].str();
        std::string id = e.create_session(parent, body["title"].str(), agent);
        if (id.empty()) { put(out, 500, Json::object().set("_tag", "UnknownError").set("message", "The session couldn't be made")); return true; }
        std::string dir = body["location"]["directory"].str();
        if (!dir.empty()) {
            if (!vfs::is_dir(dir)) {
                e.delete_session(id);
                put(out, 404, Json::object()
                                  .set("_tag", "LocationNotFoundError")
                                  .set("location", location(dir))
                                  .set("message", "No such folder: " + dir));
                return true;
            }
            e.set_session_cwd(id, dir);
        }
        std::string model = model_of(body["model"]);
        if (!model.empty()) e.set_session_model(id, model);
        std::string variant = body["model"]["variant"].str();
        if (!variant.empty()) e.set_session_variant(id, variant);
        Json info;
        has_session(e, id, &info);
        put(out, 200, Json::object().set("data", info));
        return true;
    }
    if (parts.size() == 2 && parts[1] == "active" && m == "GET") {
        Json d = Json::object();
        for (const auto& id : e.busy_ids())
            if (starts_with(id, "ses")) d[id] = Json::object().set("type", "running");
        put(out, 200, Json::object().set("data", d));
        return true;
    }
    if (parts.size() < 2) return false;
    const std::string& sid = parts[1];
    Json info;
    if (!has_session(e, sid, &info)) {
        put(out, 404, not_found("SessionNotFoundError", "sessionID", sid, "Session not found: " + sid));
        return true;
    }
    std::string sub = parts.size() > 2 ? parts[2] : "";
    if (sub.empty()) {
        if (m == "GET") { put(out, 200, Json::object().set("data", info)); return true; }
        if (m == "DELETE") {
            e.abort(sid);
            e.delete_session(sid);
            none(out);
            return true;
        }
        if (m == "PATCH") {
            if (body["title"].is_string()) e.rename_session(sid, body["title"].str());
            if (body["archived"].is_bool()) e.archive_session(sid, body["archived"].boolean());
            none(out);
            return true;
        }
        return false;
    }
    if (sub == "context" && parts.size() == 3 && m == "GET") {
        // What the model is sent: from the last summary on.
        std::vector<Json> all;
        bool busy = e.busy(sid);
        e.with_session(sid, [&](const SessionInfo& s) { all = messages_v2(s, busy); });
        size_t from = 0;
        for (size_t i = 0; i < all.size(); i++)
            if (all[i]["type"].str() == "compaction") from = i;
        Json d = Json::array();
        for (size_t i = from; i < all.size(); i++) d.push_back(std::move(all[i]));
        put(out, 200, Json::object().set("data", d));
        return true;
    }
    if (sub == "diff" && parts.size() == 3 && m == "GET") {
        std::string dir;
        e.with_session(sid, [&](const SessionInfo& s) { dir = dir_of(s.cwd); });
        size_t budget = kPatchBytes;
        Json d = Json::array();
        for (auto& f : e.session_diff(sid, true)) d.push_back(file_diff(dir, f.path, f.patch, f.added, f.removed, f.status, budget));
        put(out, 200, Json::object().set("data", d));
        return true;
    }
    if (sub == "message" && parts.size() == 3 && m == "GET") {
        std::vector<Json> all;
        bool busy = e.busy(sid);
        e.with_session(sid, [&](const SessionInfo& s) { all = messages_v2(s, busy); });
        std::string type = q.get("type");
        if (!type.empty()) {
            std::vector<Json> f;
            for (auto& j : all)
                if (j["type"].str() == type) f.push_back(std::move(j));
            all.swap(f);
        }
        std::string err;
        Json pg = page(all, q, kMessagesPage, &err);
        if (!err.empty()) { put(out, 400, invalid(err, "cursor")); return true; }
        put(out, 200, pg);
        return true;
    }
    if (sub == "message" && parts.size() == 4 && m == "GET") {
        Json found;
        bool busy = e.busy(sid);
        e.with_session(sid, [&](const SessionInfo& s) {
            for (auto& j : messages_v2(s, busy))
                if (j["id"].str() == parts[3]) found = j;
        });
        if (found.is_null()) {
            put(out, 404, Json::object()
                              .set("_tag", "MessageNotFoundError")
                              .set("sessionID", sid)
                              .set("messageID", parts[3])
                              .set("message", "Message not found: " + parts[3]));
            return true;
        }
        put(out, 200, Json::object().set("data", found));
        return true;
    }
    if (sub == "prompt" && m == "POST") {
        std::string text = body["text"].str();
        if (!body["text"].is_string()) { put(out, 400, invalid("text is required", "text")); return true; }
        std::string delivery = body["delivery"].str("steer");
        if (delivery != "steer" && delivery != "queue") delivery = "steer";
        PromptInput in;
        in.session_id = sid;
        in.text = text;
        std::string mid = body["id"].str();
        in.message_id = starts_with(mid, "msg_") ? mid : new_id("msg");
        in.steer = delivery == "steer" && e.busy(sid);
        Json files = Json::array();
        for (const auto& f : body["files"].elements()) {
            std::string data = f["data"].str(), mime = f["mime"].str();
            if (data.empty() || mime.empty() || !valid_b64(data)) continue;
            Part p;
            p.id = new_id("prt");
            p.type = "file";
            p.mime = mime;
            p.data = data;
            p.path = f["name"].str("attachment");
            in.files.push_back(p);
            files.push_back(f);
        }
        std::string err;
        if (!e.prompt(in, &err)) {
            put(out, 409, Json::object().set("_tag", "ConflictError").set("message", err.empty() ? "The prompt couldn't be sent" : err));
            return true;
        }
        put(out, 200, Json::object().set("data", inbox_user(sid, in.message_id, now_ms(), text, files, delivery)));
        return true;
    }
    if (sub == "interrupt" && m == "POST") {
        bool was = e.busy(sid);
        if (was) e.abort(sid);
        put(out, 200, Json::object().set("interrupted", was));
        return true;
    }
    if (sub == "compact" && m == "POST") {   // answered at once: the events say when it is done
        std::string id = body["id"].str();
        if (!starts_with(id, "msg_")) id = new_id("msg");
        if (e.busy(sid)) { put(out, 409, Json::object().set("_tag", "SessionBusyError").set("sessionID", sid).set("message", "The session is busy")); return true; }
        if (!e.compact_later(sid)) { put(out, 503, Json::object().set("_tag", "ServiceUnavailableError").set("message", "No thread is free")); return true; }
        Json d = Json::object().set("id", id).set("sessionID", sid).set("time", Json::object().set("created", (double)now_ms()));
        d.set("type", "compaction").set("payload", Json::object()).set("delivery", body["delivery"].str("steer"));
        put(out, 200, Json::object().set("data", d));
        return true;
    }
    if (sub == "agent" && m == "POST") {
        std::string a = body["agent"].str();
        if (a.empty() || !e.agents().get(a)) {
            put(out, 404, not_found("AgentNotFoundError", "agentID", a, "Agent not found: " + a));
            return true;
        }
        e.set_session_agent(sid, a);
        none(out);
        return true;
    }
    if (sub == "model" && m == "POST") {
        std::string model = model_of(body["model"]);
        if (model.empty()) { put(out, 400, invalid("model is required", "model")); return true; }
        e.set_session_model(sid, model);
        e.set_session_variant(sid, body["model"]["variant"].str());
        none(out);
        return true;
    }
    if (sub == "fork" && m == "POST") {
        std::string before = body["before"].str(), up_to;
        bool empty_fork = false;
        if (!before.empty()) {
            e.with_session(sid, [&](const SessionInfo& s) {
                for (size_t i = 0; i < s.messages.size(); i++)
                    if (s.messages[i].id == before) {
                        if (i == 0) empty_fork = true;
                        else up_to = s.messages[i - 1].id;
                    }
            });
        }
        std::string nid = empty_fork ? e.create_session("", info["title"].str()) : e.fork_session(sid, up_to);
        Json ninfo;
        if (nid.empty() || !has_session(e, nid, &ninfo)) {
            put(out, 409, Json::object().set("_tag", "ConflictError").set("message", "The session couldn't be forked"));
            return true;
        }
        put(out, 200, Json::object().set("data", ninfo));
        return true;
    }
    if (sub == "generate" && m == "POST") {   // /btw: an answer that stays out of the chat
        std::string text, err;
        llm::Usage u;
        double cost = 0;
        if (trim(body["prompt"].str()).empty()) { put(out, 400, invalid("prompt is required", "prompt")); return true; }
        if (!e.aside(sid, body["prompt"].str(), text, &err, &u, &cost)) {
            put(out, 503, Json::object().set("_tag", "ServiceUnavailableError").set("message", err.empty() ? "The model gave no answer" : err));
            return true;
        }
        put(out, 200, Json::object().set("data", Json::object().set("text", text).set("tokens", tokens(u)).set("cost", cost)));
        return true;
    }
    if (sub == "shell" && m == "POST") {
        std::string err;
        if (!e.run_shell(sid, body["command"].str(), &err)) {
            put(out, 409, Json::object().set("_tag", "ConflictError").set("message", err.empty() ? "The command didn't run" : err));
            return true;
        }
        none(out);
        return true;
    }
    if (sub == "command" && m == "POST") {
        std::string err;
        if (!e.run_command(sid, body["name"].str(), body["text"].str(), &err)) {
            put(out, 409, Json::object().set("_tag", "ConflictError").set("message", err.empty() ? "The command didn't run" : err));
            return true;
        }
        none(out);
        return true;
    }
    if (sub == "view" && m == "POST") { none(out); return true; }
    if (sub == "inbox" && parts.size() == 3 && m == "GET") {
        Json d = Json::array();
        for (const auto& p : e.queued(sid))
            d.push_back(inbox_user(sid, inbox_id(p), 0, p.text, Json(), p.steer ? "steer" : "queue"));
        put(out, 200, Json::object().set("data", d));
        return true;
    }
    if (sub == "inbox" && parts.size() == 4 && m == "DELETE") {
        for (const auto& p : e.queued(sid))
            if (inbox_id(p) == parts[3]) e.queue_remove(sid, p.queue_id);
        none(out);
        return true;
    }
    if (sub == "permission" && parts.size() == 3 && m == "GET") {
        Json d = Json::array();
        for (const auto& r : e.pending_permissions(sid)) d.push_back(permission_v2(r.to_json()));
        put(out, 200, Json::object().set("data", d));
        return true;
    }
    if (sub == "permission" && parts.size() == 4 && m == "GET") {
        for (const auto& r : e.pending_permissions(sid))
            if (r.id == parts[3]) {
                put(out, 200, Json::object().set("data", permission_v2(r.to_json())));
                return true;
            }
        put(out, 404, Json::object().set("_tag", "PermissionNotFoundError").set("message", "No such request: " + parts[3]));
        return true;
    }
    if (sub == "permission" && parts.size() == 5 && parts[4] == "reply" && m == "POST") {
        std::string d = body["decision"].str();
        if (d != "once" && d != "always" && d != "reject") { put(out, 400, invalid("decision must be once, always or reject", "decision")); return true; }
        if (!e.reply_permission(parts[3], d, body["message"].str())) {
            put(out, 404, Json::object().set("_tag", "PermissionNotFoundError").set("message", "No such request: " + parts[3]));
            return true;
        }
        none(out);
        return true;
    }
    if (sub == "form" && parts.size() == 3 && m == "GET") {
        Json d = Json::array();
        for (const auto& qr : e.pending_questions(sid)) d.push_back(form_of(qr.to_json()));
        put(out, 200, Json::object().set("data", d));
        return true;
    }
    if (sub == "form" && parts.size() >= 4) {
        std::string qid = starts_with(parts[3], "frm_") ? parts[3].substr(4) : parts[3];
        Json questions, form;
        bool found = false;
        for (const auto& qr : e.pending_questions(sid))
            if (qr.id == qid) { questions = qr.questions; form = form_of(qr.to_json()); found = true; }
        if (!found) {
            put(out, 404, Json::object().set("_tag", "FormNotFoundError").set("message", "No such form: " + parts[3]));
            return true;
        }
        if (parts.size() == 4 && m == "GET") {
            form["state"] = Json::object().set("status", "pending");
            put(out, 200, Json::object().set("data", form));
            return true;
        }
        if (parts.size() == 5 && parts[4] == "reply" && m == "POST") {
            e.reply_question(qid, answers_of(questions, body["answer"]));
            none(out);
            return true;
        }
        if (parts.size() == 4 && m == "DELETE") {
            e.reject_question(qid);
            none(out);
            return true;
        }
    }
    return false;
}

}  // namespace

bool route(Engine& e, const std::string& m, const std::string& path, const Query& q, const Json& body,
           const std::vector<std::string>& urls, Reply& out) {
    if (!starts_with(path, "/api/")) return false;
    std::vector<std::string> parts;
    for (const auto& p : split(path.substr(5), '/', false))
        if (!p.empty()) parts.push_back(url_decode(p));
    if (parts.empty()) return false;
    const std::string& top = parts[0];
    std::string dir = query_dir(q, e);

    if (top == "info" && parts.size() == 1 && m == "GET") {
        Json u = Json::array();
        for (const auto& x : urls) u.push_back(x);
        Json j = Json::object();
        j["version"] = version();
        j["pid"] = 0;
        j["hostname"] = "OpenCodeNX";
        j["urls"] = u;
        j["paths"] = Json::object().set("tmp", vfs::join(e.data_dir(), "tmp"));
        j["capabilities"] = Json::object().set("persistentPty", false);
        put(out, 200, j);
        return true;
    }
    if (top == "location" && parts.size() == 1 && m == "GET") {
        Json pj = Json::object().set("id", project_id(dir)).set("directory", dir).set("canonical", dir);
        put(out, 200, Json::object().set("directory", dir).set("project", pj));
        return true;
    }
    if (top == "location" && parts.size() == 2 && parts[1] == "reload" && m == "POST") {
        e.reload();
        none(out);
        return true;
    }
    if (top == "project" && parts.size() == 1 && m == "GET") {
        std::map<std::string, int64_t> last;
        for (const auto& s : e.list_sessions(true)) {
            int64_t& t = last[dir_of(s.cwd)];
            t = std::max(t, s.updated);
        }
        Json arr = Json::array();
        if (q.get("archived") != "true")
            for (const auto& d : known_dirs(e)) arr.push_back(project_json(e, d, last.count(d) ? last[d] : 0));
        put(out, 200, arr);
        return true;
    }
    if (top == "session") return session_route(e, m, parts, q, body, out);
    if (top == "model" && parts.size() == 1 && m == "GET") {
        Json d = Json::array();
        for (auto& j : usable_models(e)) d.push_back(std::move(j));
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "model" && parts.size() == 2 && parts[1] == "default" && m == "GET") {
        std::string em = e.config().effective_model();
        Json found;
        size_t slash = em.find('/');
        if (slash != std::string::npos)
            for (const auto& p : e.config().providers)
                if (p.id == em.substr(0, slash))
                    for (const auto& mi : p.models)
                        if (mi.id == em.substr(slash + 1)) found = model_info(p, mi);
        put(out, 200, Json::object().set("location", location(dir)).set("data", found));
        return true;
    }
    if (top == "provider" && parts.size() == 1 && m == "GET") {
        std::vector<Json> ps;
        usable_models(e, &ps);
        Json d = Json::array();
        for (auto& j : ps) d.push_back(std::move(j));
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "agent" && parts.size() == 1 && m == "GET") {
        Json d = Json::array();
        for (const auto& a : e.agents().all())
            if (!a.disabled) d.push_back(agent_info(a));
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "command" && parts.size() == 1 && m == "GET") {
        Json d = Json::array();
        for (const auto& c : e.commands()) {
            Json cj = Json::object().set("name", c.name);
            if (!c.description.empty()) cj["description"] = c.description;
            d.push_back(cj);
        }
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "skill" && parts.size() == 1 && m == "GET") {
        Json d = Json::array();
        for (const auto& s : e.skills()) {
            Json sj = Json::object().set("id", s.name).set("name", s.name);
            if (!s.description.empty()) sj["description"] = s.description;
            sj["path"] = s.path;
            std::string content;
            vfs::read_file(s.path, content, 256 * 1024);
            sj["content"] = content;
            d.push_back(sj);
        }
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "reference" && parts.size() == 1 && m == "GET") {
        Json d = Json::array();
        const Json all = e.reference_list();
        for (const auto& r : all.elements()) {
            Json j = r;
            j.erase("status");
            j.erase("error");
            d.push_back(j);
        }
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "permission" && parts.size() == 2 && parts[1] == "request" && m == "GET") {
        Json d = Json::array();
        for (const auto& r : e.pending_permissions()) d.push_back(permission_v2(r.to_json()));
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "form" && parts.size() == 1 && m == "GET") {
        Json d = Json::array();
        for (const auto& qr : e.pending_questions()) d.push_back(form_of(qr.to_json()));
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "mcp" && parts.size() == 1 && m == "GET") {
        Json d = Json::array();
        for (const auto& s : e.mcp().status()) {
            Json sj = Json::object().set("status", s.status == "connecting" ? "pending" : s.status);
            if (s.status == "failed") sj["error"] = s.error;
            Json j = Json::object().set("name", s.name).set("status", sj);
            if (!s.server_name.empty()) j["title"] = s.server_name;
            d.push_back(j);
        }
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "mcp" && parts.size() == 2 && parts[1] == "resource" && m == "GET") {
        Json lists[2] = {Json::array(), Json::array()};
        for (const auto& s : e.mcp().status()) {
            if (s.status != "connected" || !e.mcp().capabilities(s.name).has("resources")) continue;
            for (bool tpl : {false, true}) {
                std::vector<Json> got;
                std::string err;
                e.mcp().list_resources(s.name, tpl, got, err);
                const char* uri = tpl ? "uriTemplate" : "uri";
                for (const auto& x : got) {
                    Json j = Json::object().set("server", s.name).set("name", x["name"].str(x["title"].str())).set(uri, x[uri].str());
                    for (const char* k : {"description", "mimeType"})
                        if (x[k].is_string()) j[k] = x[k].str();
                    lists[tpl].push_back(j);
                }
            }
        }
        put(out, 200, Json::object().set("location", location(dir)).set("data", Json::object().set("resources", lists[0]).set("templates", lists[1])));
        return true;
    }
    if (top == "experimental" && parts.size() == 4 && parts[1] == "mcp" && (parts[3] == "connect" || parts[3] == "disconnect") && m == "POST") {
        if (parts[3] == "connect" ? e.mcp().connect(parts[2]) : e.mcp().disconnect(parts[2])) none(out);
        else put(out, 404, not_found("McpServerNotFoundError", "server", parts[2], "MCP server not found: " + parts[2]));
        return true;
    }
    if (top == "plugin" && parts.size() == 1 && m == "GET") {
        Json d = Json::array();
        const Json all = e.plugin_status();
        for (const auto& p : all["plugins"].elements()) {
            const std::string spec = p["spec"].str();
            const bool file = starts_with(spec, "file://") || starts_with(spec, "/");
            Json j = Json::object();
            if (!p["name"].str().empty()) j["id"] = p["name"].str();
            j["source"] = Json::object().set("type", file ? "local" : "package").set(file ? "path" : "target", starts_with(spec, "file://") ? spec.substr(7) : spec);
            j["features"] = Json::object().set("server", true);
            j["state"] = p["status"].str() == "loaded" ? Json::object().set("status", "active")
                                                       : Json::object().set("status", "failed").set("error", p["error"].str());
            d.push_back(j);
        }
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "vcs" && parts.size() == 2 && parts[1] == "branch" && m == "GET") {
        Json d = Json::array();
        std::vector<nxsh::git::WorkFile> files;
        std::string work;
        if (nxsh::git::work_status(dir, files, &work, false)) {
            nxsh::Options o;
            o.cwd = work;
            o.timeout_ms = 20000;
            for (const auto& b : split(nxsh::run("git for-each-ref --sort=-committerdate '--format=%(refname:short)' refs/heads", o).output, '\n', false)) d.push_back(b);
        }
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "vcs" && parts.size() <= 2 && m == "GET") {
        const std::string what = parts.size() == 2 ? parts[1] : "";
        std::vector<nxsh::git::WorkFile> files;
        std::string work;
        if (what.empty()) {
            Json v = Json::object(), b = Json::object();
            if (nxsh::git::work_status(dir, files, &work, false)) {
                std::string head;
                v["provider"] = "git";
                if (vfs::read_file(vfs::join(work, ".git/HEAD"), head, 4096) && starts_with(head, "ref: refs/heads/")) b["current"] = trim(head.substr(16));
            }
            v["branch"] = b;
            put(out, 200, Json::object().set("location", location(dir)).set("data", v));
            return true;
        }
        // "branch" and "committed" compare with another commit.
        if (what == "status" || (what == "diff" && q.get("mode") == "working")) {
            Json d = Json::array();
            if (nxsh::git::work_status(dir, files, &work)) {
                std::map<std::string, std::string> patches;
                if (what == "diff" && !files.empty()) {
                    nxsh::Options o;
                    o.cwd = work;
                    o.timeout_ms = 20000;
                    std::string t = nxsh::run("git diff --no-color --no-ext-diff HEAD", o).output;
                    for (size_t at = starts_with(t, "diff --git ") ? 0 : std::string::npos; at != std::string::npos;) {
                        size_t next = t.find("\ndiff --git ", at);
                        std::string one = t.substr(at, next == std::string::npos ? next : next + 1 - at);
                        at = next == std::string::npos ? next : next + 1;
                        size_t eol = one.find('\n'), b = one.rfind(" b/", eol);
                        if (b != std::string::npos) patches[one.substr(b + 3, eol - b - 3)] = one;
                    }
                }
                std::string base = work == "/" ? work : work + "/";
                size_t budget = kPatchBytes;
                for (const auto& f : files) {
                    std::string rel = starts_with(f.path, base) ? f.path.substr(base.size()) : f.path;
                    if (what == "diff") {
                        auto p = patches.find(rel);
                        d.push_back(file_diff(work, rel, p == patches.end() ? "" : p->second, f.added, f.removed, git_status(f.status), budget));
                    } else {
                        d.push_back(Json::object()
                                        .set("file", rel)
                                        .set("additions", (double)f.added)
                                        .set("deletions", (double)f.removed)
                                        .set("status", git_status(f.status)));
                    }
                }
            }
            put(out, 200, Json::object().set("location", location(dir)).set("data", d));
            return true;
        }
    }
    if (top == "fs" && parts.size() == 2 && parts[1] == "find" && m == "GET") {
        std::string want = to_lower(q.get("query")), type = q.get("type");
        long limit = atol(q.get("limit").c_str());
        limit = limit <= 0 ? 50 : std::min(limit, 200L);
        std::string base = dir == "/" ? dir : dir + "/";
        Json d = Json::array();
        vfs::WalkOptions wo;
        wo.max_depth = 8;
        wo.skip_dirs = {"Nintendo", "emuMMC", ".git"};
        vfs::walk(dir, wo, [&](const std::string& vp, const vfs::Entry& en) {
            if (vp.size() <= base.size() || type == (en.is_dir ? "file" : "directory")) return true;
            std::string rel = vp.substr(base.size());
            if (want.empty() || to_lower(rel).find(want) != std::string::npos)
                d.push_back(Json::object().set("path", rel).set("type", en.is_dir ? "directory" : "file"));
            return (long)d.size() < limit;
        });
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "fs" && parts.size() == 2 && parts[1] == "list" && m == "GET") {
        std::string rel = q.get("path");
        while (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
        if (rel.find("..") != std::string::npos) { put(out, 400, invalid("path must stay inside the location", "path")); return true; }
        std::string full = rel.empty() ? dir : vfs::join(dir, rel);
        std::vector<vfs::Entry> ents;
        if (!vfs::list_dir(full, ents)) {
            put(out, 404, Json::object().set("_tag", "FileNotFoundError").set("path", rel).set("message", "No such folder: " + full));
            return true;
        }
        std::sort(ents.begin(), ents.end(), [](const vfs::Entry& a, const vfs::Entry& b) {
            if (a.is_dir != b.is_dir) return a.is_dir;
            return to_lower(a.name) < to_lower(b.name);
        });
        Json d = Json::array();
        for (const auto& en : ents)
            d.push_back(Json::object()
                            .set("path", rel.empty() ? en.name : rel + "/" + en.name)
                            .set("type", en.is_dir ? "directory" : "file"));
        put(out, 200, Json::object().set("location", location(dir)).set("data", d));
        return true;
    }
    if (top == "experimental" && parts.size() == 2 && parts[1] == "push" && m == "GET") {
        Json info = Json::object();
        info["settings"] = Json::object().set("paused", false);
        info["devices"] = Json::array();
        info["sessions"] = Json::object();
        put(out, 200, Json::object().set("data", info));
        return true;
    }
    if (top == "experimental" && parts.size() == 3 && parts[1] == "voice" && parts[2] == "models" && m == "GET") {
        put(out, 200, Json::object().set("data", Json::object().set("models", Json::array())));
        return true;
    }
    return false;
}

// ── The event stream ──

Stream::Stream(Engine& e) : e_(e), seq_base_(now_ms() * 1000) {}

Json Stream::connected() {
    Json j = Json::object();
    j["id"] = new_id("evt");
    j["type"] = "server.connected";
    j["data"] = Json::object();
    return j;
}

Json Stream::make(const std::string& type, const std::string& session, Json data, int durable_version) {
    Json j = Json::object();
    j["id"] = new_id("evt");
    j["created"] = (double)now_ms();
    j["type"] = type;
    if (durable_version && !session.empty()) {
        int64_t& n = seq_[session];
        j["durable"] = Json::object()
                           .set("aggregateID", session)
                           .set("seq", (double)(seq_base_ + n++))
                           .set("version", durable_version);
    }
    auto it = sessions_.find(session);
    if (!session.empty() && it != sessions_.end()) j["location"] = location(it->second.directory);
    j["data"] = std::move(data);
    return j;
}

void Stream::push(std::vector<Json>& out, Json ev) {
    if (!types.empty() && !types.count(ev["type"].str())) return;
    out.push_back(std::move(ev));
}

void Stream::end_parts(const std::string& mid, std::vector<Json>& out) {
    auto it = msgs_.find(mid);
    if (it == msgs_.end()) return;
    MessageSeen& ms = it->second;
    std::string sid = ms.session;
    // The text the engine has for each part now: what the deltas built.
    std::map<std::string, Part> now;
    e_.with_session(sid, [&](const SessionInfo& s) {
        for (const auto& m : s.messages)
            if (m.id == mid)
                for (const auto& p : m.parts) now[p.id] = p;
    });
    for (auto& kv : ms.parts) {
        PartSeen& ps = kv.second;
        if (ps.kind == "tool" && ps.stage == 1 && now.count(kv.first)) {
            const Part& p = now[kv.first];
            std::string cid = p.call_id.empty() ? kv.first : p.call_id;
            Json input = p.state.input.is_object() ? p.state.input : Json::parse_or(p.state.raw_input, Json::object());
            if (!input.is_object()) input = Json::object();
            auto base = [&] { return Json::object().set("sessionID", sid).set("assistantMessageID", mid).set("id", cid); };
            push(out, make("session.tool.input.ended", sid,
                           base().set("text", p.state.raw_input.empty() ? input.dump() : p.state.raw_input), 1));
            push(out, make("session.tool.called", sid, base().set("input", input).set("executed", true), 1));
            ps.stage = 2;
        }
        if ((ps.kind == "text" || ps.kind == "reasoning") && ps.stage == 1) {
            const Part* p = now.count(kv.first) ? &now[kv.first] : nullptr;
            std::string text = p ? p->text : "";
            push(out, make("session." + ps.kind + ".ended", sid,
                           Json::object()
                               .set("sessionID", sid)
                               .set("assistantMessageID", mid)
                               .set("ordinal", ps.ordinal)
                               .set("text", text),
                           1));
            ps.stage = 2;
        }
    }
}

void Stream::part(const Json& pj, std::vector<Json>& out) {
    std::string sid = pj["sessionID"].str(), mid = pj["messageID"].str(), pid = pj["id"].str();
    if (sid.empty() || mid.empty()) return;
    auto mit = msgs_.find(mid);
    if (mit == msgs_.end()) return;   // one from before this stream opened
    MessageSeen& ms = mit->second;
    Part p = Part::from_json(pj);
    if (ms.role == "user") {
        if (p.type == "text" && !p.synthetic && !ms.started && !p.text.empty()) {
            ms.started = true;
            Json item = Json::object()
                            .set("type", "user")
                            .set("payload", Json::object().set("text", p.text))
                            .set("delivery", "steer");
            push(out, make("session.inbox.enqueued", sid,
                           Json::object().set("sessionID", sid).set("inboxID", mid).set("item", item), 1));
            push(out, make("session.inbox.delivered", sid, Json::object().set("sessionID", sid).set("inboxID", mid), 1));
        }
        return;
    }
    if (ms.role != "assistant" || p.synthetic) return;
    auto base = [&] { return Json::object().set("sessionID", sid).set("assistantMessageID", mid); };
    if (p.type == "text" || p.type == "reasoning") {
        PartSeen& ps = ms.parts[pid];
        if (ps.kind.empty()) {
            ps.kind = p.type;
            ps.ordinal = ms.next_ordinal++;
        }
        if (ps.stage == 0) {
            push(out, make("session." + p.type + ".started", sid, base().set("ordinal", ps.ordinal), 1));
            ps.stage = 1;
        }
        if (ps.stage == 1 && p.text.size() > ps.sent) {
            push(out, make("session." + p.type + ".delta", sid, base().set("ordinal", ps.ordinal).set("delta", p.text.substr(ps.sent))));
            ps.sent = p.text.size();
        }
        if (ps.stage == 1 && p.time_end) {
            push(out, make("session." + p.type + ".ended", sid, base().set("ordinal", ps.ordinal).set("text", p.text), 1));
            ps.stage = 2;
        }
        return;
    }
    if (p.type != "tool") return;
    PartSeen& ps = ms.parts[pid];
    ps.kind = "tool";
    std::string cid = p.call_id.empty() ? pid : p.call_id;
    const std::string& st = p.state.status;
    if (ps.stage < 1) {
        push(out, make("session.tool.input.started", sid, base().set("id", cid).set("name", p.tool), 1));
        ps.stage = 1;
    }
    if (st == "pending") return;
    if (ps.stage < 2) {
        Json input = p.state.input.is_object() ? p.state.input : Json::object();
        push(out, make("session.tool.input.ended", sid,
                       base().set("id", cid).set("text", p.state.raw_input.empty() ? input.dump() : p.state.raw_input), 1));
        push(out, make("session.tool.called", sid, base().set("id", cid).set("input", input).set("executed", true), 1));
        ps.stage = 2;
    }
    if (ps.stage < 3 && (st == "completed" || st == "error")) {
        Json d = base().set("id", cid);
        if (st == "completed") {
            Json c = Json::array();
            c.push_back(Json::object().set("type", "text").set("text", p.state.output));
            d["content"] = c;
            if (p.state.metadata.is_object()) d["metadata"] = p.state.metadata;
            d["executed"] = true;
            push(out, make("session.tool.success", sid, d, 2));
        } else {
            d["error"] = error("ToolError", p.state.error.empty() ? p.state.output : p.state.error);
            if (p.state.metadata.is_object()) d["metadata"] = p.state.metadata;
            d["executed"] = true;
            push(out, make("session.tool.failed", sid, d, 2));
        }
        ps.stage = 3;
    }
}

void Stream::delta(const Json& d, std::vector<Json>& out) {
    std::string sid = d["sessionID"].str(), mid = d["messageID"].str(), pid = d["partID"].str();
    auto mit = msgs_.find(mid);
    if (mit == msgs_.end() || mit->second.role != "assistant") return;
    auto pit = mit->second.parts.find(pid);
    if (pit == mit->second.parts.end()) return;
    PartSeen& ps = pit->second;
    if ((ps.kind != "text" && ps.kind != "reasoning") || ps.stage != 1 || d["field"].str() != "text") return;
    std::string piece = d["delta"].str();
    if (piece.empty()) return;
    push(out, make("session." + ps.kind + ".delta", sid,
                   Json::object()
                       .set("sessionID", sid)
                       .set("assistantMessageID", mid)
                       .set("ordinal", ps.ordinal)
                       .set("delta", piece)));
    ps.sent += piece.size();
}

void Stream::message(const Json& info, std::vector<Json>& out) {
    std::string sid = info["sessionID"].str(), mid = info["id"].str(), role = info["role"].str();
    if (sid.empty() || mid.empty()) return;
    MessageSeen& ms = msgs_[mid];
    ms.session = sid;
    ms.role = role;
    if (role == "user" && info["synthetic"].boolean() && !ms.started) {
        ms.started = true;   // a hidden "continue" or a tool's note: the model's, not the user's
        return;
    }
    if (role != "assistant" || info["summary"].boolean()) return;
    if (!ms.step) {
        ms.step = true;
        Json mr = model_ref(info["model"].str(), info["variant"].str());
        push(out, make("session.step.started", sid,
                       Json::object()
                           .set("sessionID", sid)
                           .set("assistantMessageID", mid)
                           .set("agent", info["agent"].str("build"))
                           .set("model", mr.is_null() ? Json::object().set("id", "unknown").set("providerID", "unknown") : mr)
                           .set("started", (double)info["time"]["created"].integer(now_ms())),
                       1));
    }
    if (!ms.ended && info["time"]["completed"].integer() > 0) {
        end_parts(mid, out);
        ms.ended = true;
        std::string err = info["error"].str(), fin = info["finish"].str();
        SessionSeen& ss = sessions_[sid];
        if (fin == "aborted" || err == "Aborted") {
            ss.interrupted = true;
            push(out, make("session.step.ended", sid,
                           Json::object()
                               .set("sessionID", sid)
                               .set("assistantMessageID", mid)
                               .set("finish", "unknown")
                               .set("rawFinish", fin.empty() ? "aborted" : fin)
                               .set("cost", info["cost"].number())
                               .set("tokens", tokens_from(info["tokens"])),
                           1));
        } else if (!err.empty()) {
            ss.failed = true;
            ss.error = err;
            push(out, make("session.step.failed", sid,
                           Json::object()
                               .set("sessionID", sid)
                               .set("assistantMessageID", mid)
                               .set("error", error("ProviderError", err))
                               .set("cost", info["cost"].number())
                               .set("tokens", tokens_from(info["tokens"])),
                           1));
        } else {
            push(out, make("session.step.ended", sid,
                           Json::object()
                               .set("sessionID", sid)
                               .set("assistantMessageID", mid)
                               .set("finish", finish_of(fin))
                               .set("rawFinish", fin)
                               .set("cost", info["cost"].number())
                               .set("tokens", tokens_from(info["tokens"])),
                           1));
        }
    }
}

void Stream::translate(const Event& ev, std::vector<Json>& out) {
    const std::string& t = ev.type;
    const Json& p = ev.properties;
    if (t == "message.part.delta") { delta(p, out); return; }
    if (t == "message.part.updated") { part(p["part"], out); return; }
    if (t == "message.updated") { message(p["info"], out); return; }
    if (t == "session.status") {
        std::string sid = p["sessionID"].str(), st = p["status"].str();
        SessionSeen& ss = sessions_[sid];
        if (st == "busy" || st == "retry") {
            if (!ss.running) {
                ss.running = true;
                ss.failed = ss.interrupted = false;
                ss.error.clear();
                push(out, make("session.execution.started", sid, Json::object().set("sessionID", sid), 1));
            }
            Json status = Json::object().set("type", st);
            if (st == "retry") {
                status["attempt"] = (double)std::max<int64_t>(0, p["attempt"].integer());
                status["message"] = p["message"].str();
                status["next"] = (double)std::max<int64_t>(0, p["next"].integer());
            }
            push(out, make("session.status", sid, Json::object().set("sessionID", sid).set("status", status)));
            return;
        }
        if (st == "idle") {
            push(out, make("session.status", sid,
                           Json::object().set("sessionID", sid).set("status", Json::object().set("type", "idle"))));
            for (auto it = msgs_.begin(); it != msgs_.end();) {   // the turn's done: what it said is no longer needed
                if (it->second.session == sid) it = msgs_.erase(it);
                else ++it;
            }
            if (ss.running) {
                ss.running = false;
                if (ss.interrupted)
                    push(out, make("session.execution.interrupted", sid, Json::object().set("sessionID", sid).set("reason", "user"), 1));
                else if (ss.failed)
                    push(out, make("session.execution.failed", sid,
                                   Json::object().set("sessionID", sid).set("error", error("ProviderError", ss.error)), 1));
                else
                    push(out, make("session.execution.succeeded", sid, Json::object().set("sessionID", sid), 1));
            }
        }
        return;
    }
    if (t == "session.idle") {
        std::string sid = p["sessionID"].str();
        push(out, make("session.idle", sid, Json::object().set("sessionID", sid)));
        return;
    }
    if (t == "session.error") {
        // A turn that failed before its first step (no key, an unknown
        // model): the idle came first.
        std::string sid = p["sessionID"].str();
        SessionSeen& ss = sessions_[sid];
        if (!ss.failed && !p["error"].str().empty()) {
            ss.failed = true;
            push(out, make("session.execution.failed", sid,
                           Json::object().set("sessionID", sid).set("error", error("ProviderError", p["error"].str())), 1));
        }
        return;
    }
    if (t == "session.created" || t == "session.updated") {
        const Json& info = p["info"];
        std::string sid = info["id"].str();
        if (sid.empty()) return;
        bool known = sessions_.count(sid) > 0;
        SessionSeen& ss = sessions_[sid];
        ss.directory = dir_of(info["cwd"].str());
        std::string title = info["title"].str(), agent = info["agent"].str(), model = info["model"].str();
        if (t == "session.created") {
            Json d = Json::object();
            d["sessionID"] = sid;
            d["projectID"] = project_id(ss.directory);
            d["location"] = location(ss.directory);
            if (!info["parentID"].str().empty()) d["parentID"] = info["parentID"].str();
            d["slug"] = sid;
            if (!title.empty()) d["title"] = title;
            if (!agent.empty()) d["agent"] = agent;
            Json mr = model_ref(model);
            if (!mr.is_null()) d["model"] = mr;
            d["version"] = version();
            push(out, make("session.created", sid, d, 1));
        } else {
            if (!title.empty() && title != ss.title)
                push(out, make("session.renamed", sid, Json::object().set("sessionID", sid).set("title", title), 1));
            if (known && !agent.empty() && agent != ss.agent) {
                Json d = Json::object().set("sessionID", sid).set("agent", agent);
                if (!ss.agent.empty()) d["previous"] = ss.agent;
                push(out, make("session.agent.selected", sid, d, 1));
            }
            Json mr = model_ref(model);
            if (known && !mr.is_null() && model != ss.model) {
                Json d = Json::object().set("sessionID", sid).set("model", mr);
                Json pr = model_ref(ss.model);
                if (!pr.is_null()) d["previous"] = pr;
                push(out, make("session.model.selected", sid, d, 1));
            }
        }
        ss.title = title;
        ss.agent = agent;
        ss.model = model;
        return;
    }
    if (t == "session.deleted") {
        std::string sid = p["info"]["id"].str();
        if (sid.empty()) return;
        push(out, make("session.deleted", sid, Json::object().set("sessionID", sid), 2));
        sessions_.erase(sid);
        return;
    }
    if (t == "permission.asked") {
        push(out, make("permission.asked", p["sessionID"].str(), permission_v2(p)));
        return;
    }
    if (t == "permission.replied") {
        std::string r = p["reply"].str();
        if (r != "once" && r != "always") r = "reject";
        push(out, make("permission.replied", p["sessionID"].str(),
                       Json::object().set("sessionID", p["sessionID"].str()).set("requestID", p["requestID"].str()).set("reply", r)));
        return;
    }
    if (t == "question.asked") {
        questions_[p["id"].str()] = p["questions"];
        push(out, make("form.created", p["sessionID"].str(), Json::object().set("form", form_of(p))));
        return;
    }
    if (t == "question.replied") {
        std::string qid = p["requestID"].str();
        Json answer = Json::object();
        const Json& a = p["answers"];
        const Json& qs = questions_[qid];
        for (size_t i = 0; i < a.size(); i++) {
            const Json& one = a[i];
            bool multi = i < qs.size() && qs[i]["multiple"].boolean();
            if (multi) answer["q" + std::to_string(i)] = one.is_array() ? one : Json::array();
            else answer["q" + std::to_string(i)] = one.is_array() && !one.empty() ? one[0].str() : std::string();
        }
        questions_.erase(qid);
        push(out, make("form.replied", p["sessionID"].str(),
                       Json::object().set("id", "frm_" + qid).set("sessionID", p["sessionID"].str()).set("answer", answer)));
        return;
    }
    if (t == "question.rejected") {
        std::string qid = p["requestID"].str();
        questions_.erase(qid);
        push(out, make("form.cancelled", p["sessionID"].str(),
                       Json::object().set("id", "frm_" + qid).set("sessionID", p["sessionID"].str())));
        return;
    }
}

}  // namespace apiv2
}  // namespace oc
