// api_v2.hpp — OpenCode's newer HTTP API (the /api/... routes and the
// /api/event stream of "V2" events) on top of the engine, so OpenCode's own
// phone app can use the console as its OpenCode server.
//
// The shapes follow OpenCode's published protocol (packages/protocol,
// openapi.json, MIT). The engine keeps OpenCode's older data model (messages
// made of parts, the /event bus), which the WebUI uses; this file only
// translates. The phone app pairs as OpenCode does: it scans or takes the
// console's link, OpenCode's own http://host:port/auth/connect/<code>, and
// redeems the code there for a token it sends as the password of HTTP Basic
// auth (server.cpp).
#pragma once
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "core/json.hpp"

namespace oc {

class Engine;
struct Event;

namespace apiv2 {

// The version of OpenCode's API these routes follow.
extern const char* const kProtocol;
// What /api/info reports: kProtocol, then "+opencodenx." and the app's own
// version (semver build metadata, so a client comparing versions reads the
// protocol's).
std::string version();

// A request's query, decoded; "a[b]=c" (OpenCode's deepObject) is kept
// under "a[b]".
struct Query {
    std::map<std::string, std::string> kv;
    std::string get(const std::string& k) const {
        auto it = kv.find(k);
        return it == kv.end() ? "" : it->second;
    }
    bool has(const std::string& k) const { return kv.count(k) > 0; }
};
Query parse_query(const std::string& raw);

struct Reply {
    int status = 200;
    std::string body;   // JSON (204: empty)
};

// The routes under /api/ but the event stream: false when the path isn't
// one of them. urls: where the console's server answers (for /api/info).
bool route(Engine& e, const std::string& method, const std::string& path, const Query& q, const Json& body,
           const std::vector<std::string>& urls, Reply& out);

// One /api/event stream: the engine's events turned into OpenCode's V2
// events. Each stream keeps what it has said so far (which parts started,
// their place in the message, the sessions working), and numbers its events
// per session from the time it opened.
class Stream {
public:
    explicit Stream(Engine& e);
    Json connected();                                        // the first event
    void translate(const Event& ev, std::vector<Json>& out);  // zero or more V2 events
    // types: only these (OpenCode's ?types=), empty = all.
    std::set<std::string> types;

private:
    struct PartSeen {
        std::string kind;     // text | reasoning | tool
        int ordinal = 0;
        int stage = 0;        // text: 1 started, 2 ended; tool: 1 input started, 2 called, 3 done
        size_t sent = 0;      // text bytes already sent as deltas
    };
    struct MessageSeen {
        std::string role, session;
        bool started = false;   // user: told; assistant: unused
        bool step = false, ended = false;
        int next_ordinal = 0;
        std::map<std::string, PartSeen> parts;
    };
    struct SessionSeen {
        bool running = false;
        bool failed = false, interrupted = false;
        std::string error;
        std::string title, agent, model;
        std::string directory = "/";
    };
    Engine& e_;
    int64_t seq_base_;
    std::map<std::string, int64_t> seq_;
    std::map<std::string, MessageSeen> msgs_;
    std::map<std::string, SessionSeen> sessions_;
    std::map<std::string, Json> questions_;   // open questions, to read their answers
    Json make(const std::string& type, const std::string& session, Json data, int durable_version = 0);
    void push(std::vector<Json>& out, Json ev);
    void part(const Json& part, std::vector<Json>& out);
    void delta(const Json& props, std::vector<Json>& out);
    void message(const Json& info, std::vector<Json>& out);
    void end_parts(const std::string& mid, std::vector<Json>& out);
};

// Turns an engine question into OpenCode's form, and a form's answer back.
Json form_of(const Json& question_request);
Json answers_of(const Json& questions, const Json& answer);

}  // namespace apiv2
}  // namespace oc
