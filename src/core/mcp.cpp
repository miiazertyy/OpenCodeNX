// mcp.cpp — MCP clients (mcp.hpp): JSON-RPC over Streamable HTTP, the older
// HTTP + SSE, a process's standard input and output, or nxsh on a Tty.
#include "mcp.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <thread>

#include "http.hpp"
#include "nxsh.hpp"
#include "nxsh_tty.hpp"
#include "updater.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "platform/platform.hpp"

#ifndef __SWITCH__
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace oc::mcp {

namespace {

const char* kProtocol = "2025-06-18";

std::string clip_log(const std::string& s, size_t keep = 8192) {
    return s.size() > keep ? s.substr(s.size() - keep) : s;
}

// A reference from a server (the SSE endpoint) made absolute.
std::string resolve(const std::string& base, const std::string& ref) {
    if (ref.find("://") != std::string::npos) return ref;
    size_t s = base.find("://");
    size_t host_end = s == std::string::npos ? std::string::npos : base.find('/', s + 3);
    std::string origin = host_end == std::string::npos ? base : base.substr(0, host_end);
    if (starts_with(ref, "/")) return origin + ref;
    std::string dir = base.substr(0, base.find_first_of("?#"));
    dir = dir.substr(0, dir.rfind('/') + 1);
    return dir + ref;
}

// ── Transports ────────────────────────────────────────────────────────────────

class Transport {
public:
    virtual ~Transport() = default;
    virtual bool start(std::string& err) = 0;
    // A message to the server. Answers may arrive (through on_message) before
    // it returns (HTTP) or later (streams).
    virtual bool send(const Json& msg, std::string& err, const std::atomic<bool>* cancel, int timeout_ms) = 0;
    virtual void close() = 0;
    virtual std::string log() { return ""; }
    std::function<void(const Json&)> on_message;
    std::function<void(const std::string& why)> on_closed;   // the server went away
};

// Lines of JSON from a stream; other lines are the server's own messages.
struct LineSplitter {
    std::string buf, log;
    std::mutex m;
    std::function<void(const Json&)> deliver;
    void feed(const std::string& s) {
        std::vector<Json> got;
        {
            std::lock_guard<std::mutex> lk(m);
            buf += s;
            size_t nl;
            while ((nl = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, nl);
                buf.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                Json j;
                if (!line.empty() && line[0] == '{' && Json::parse(line, j, nullptr, false) && j.is_object()) got.push_back(j);
                else if (!trim(line).empty()) log = clip_log(log + line + "\n");
            }
        }
        for (auto& j : got)
            if (deliver) deliver(j);
    }
    std::string text() {
        std::lock_guard<std::mutex> lk(m);
        return log + buf;
    }
};

class HttpTransport : public Transport {
public:
    explicit HttpTransport(const ServerConfig& c) : cfg_(c) {}
    ~HttpTransport() override { close(); }
    bool start(std::string&) override { return true; }

    bool send(const Json& msg, std::string& err, const std::atomic<bool>* cancel, int timeout_ms) override {
        if (legacy_) return post_legacy(msg, err, cancel, timeout_ms);
        http::Request rq;
        rq.method = "POST";
        rq.url = cfg_.url;
        rq.headers = cfg_.headers;
        rq.headers.push_back({"Content-Type", "application/json"});
        rq.headers.push_back({"Accept", "application/json, text/event-stream"});
        {
            std::lock_guard<std::mutex> lk(m_);
            if (!session_.empty()) rq.headers.push_back({"Mcp-Session-Id", session_});
            if (!protocol_.empty()) rq.headers.push_back({"MCP-Protocol-Version", protocol_});
        }
        rq.body = msg.dump();
        rq.cancel = cancel;
        rq.timeout_sec = timeout_ms > 0 ? (timeout_ms + 999) / 1000 : 0;
        rq.low_speed_time_sec = 0;
        // An answer that comes as an event stream ends the request once it holds
        // the answer to this message.
        bool want = msg.has("id") && msg.has("method");
        int64_t id = msg["id"].integer(-1);
        bool answered = false, streaming = false;
        http::SseParser sse([&](const std::string& event, const std::string& data) {
            if (!event.empty() && event != "message") return;
            Json j;
            if (!Json::parse(data, j, nullptr, false)) return;
            if (j.has("id") && !j.has("method") && j["id"].integer(-2) == id) answered = true;
            if (on_message) on_message(j);
        });
        std::string type;
        rq.on_headers = [&](long, const std::vector<std::pair<std::string, std::string>>& hs) {
            for (const auto& h : hs) {
                std::string n = to_lower(h.first);
                if (n == "content-type") type = to_lower(h.second);
                if (n == "mcp-session-id") {
                    std::lock_guard<std::mutex> lk(m_);
                    session_ = trim(h.second);
                }
            }
            streaming = type.find("text/event-stream") != std::string::npos;
            return true;
        };
        std::string body;
        rq.on_data = [&](const char* d, size_t n) {
            if (streaming) {
                sse.feed(d, n);
                return !(want && answered);
            }
            body.append(d, n);
            return body.size() < (64u << 20);
        };
        http::Response r = http::perform(rq);
        if (answered) return true;   // the stream was ended here
        if (r.cancelled) { err = "cancelled"; return false; }
        if (!r.error.empty()) { err = r.error; return false; }
        status_ = r.status;
        if (r.status < 200 || r.status >= 300) {
            std::string text = trim(r.body.empty() ? body : r.body);
            err = "HTTP " + std::to_string(r.status) + (text.empty() ? "" : ": " + text.substr(0, 300));
            return false;
        }
        if (streaming) {
            sse.finish();
            return true;
        }
        if (type.find("json") != std::string::npos && !trim(body).empty()) {
            Json j;
            if (!Json::parse(body, j, nullptr, false)) { err = "the server's answer is not JSON"; return false; }
            if (j.is_array()) {
                for (const auto& e : j.elements())
                    if (on_message) on_message(e);
            } else if (on_message)
                on_message(j);
        }
        return true;
    }
    long last_status() const { return status_; }
    void set_protocol(const std::string& p) {
        std::lock_guard<std::mutex> lk(m_);
        protocol_ = p;
    }

    // The older transport: a GET event stream that names where to POST.
    bool start_legacy(std::string& err, int timeout_ms) {
        legacy_ = true;
        std::weak_ptr<State> weak = state_;
        auto st = state_;
        ServerConfig cfg = cfg_;
        auto deliver = on_message;
        auto closed = on_closed;
        reader_ = std::thread([st, cfg, deliver, closed] {
            http::Request rq;
            rq.url = cfg.url;
            rq.headers = cfg.headers;
            rq.headers.push_back({"Accept", "text/event-stream"});
            rq.cancel = &st->stop;
            http::SseParser sse([&](const std::string& event, const std::string& data) {
                if (event == "endpoint") {
                    std::lock_guard<std::mutex> lk(st->m);
                    st->endpoint = resolve(cfg.url, trim(data));
                    st->cv.notify_all();
                    return;
                }
                Json j;
                if (Json::parse(data, j, nullptr, false) && deliver) deliver(j);
            });
            rq.on_data = [&](const char* d, size_t n) {
                sse.feed(d, n);
                return !st->stop.load();
            };
            http::Response r = http::perform(rq);
            std::lock_guard<std::mutex> lk(st->m);
            st->ended = true;
            st->error = !r.error.empty() ? r.error : r.status && (r.status < 200 || r.status >= 300) ? "HTTP " + std::to_string(r.status) : "the event stream ended";
            st->cv.notify_all();
            if (!st->stop.load() && closed) closed(st->error);
        });
        std::unique_lock<std::mutex> lk(st->m);
        st->cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&] { return !st->endpoint.empty() || st->ended; });
        if (st->endpoint.empty()) {
            err = st->ended ? st->error : "the server named no endpoint in time";
            return false;
        }
        return true;
    }

    void close() override {
        state_->stop = true;
        if (reader_.joinable()) reader_.join();
    }

private:
    struct State {
        std::mutex m;
        std::condition_variable cv;
        std::string endpoint, error;
        bool ended = false;
        std::atomic<bool> stop{false};
    };
    ServerConfig cfg_;
    std::mutex m_;
    std::string session_, protocol_;
    long status_ = 0;
    bool legacy_ = false;
    std::shared_ptr<State> state_ = std::make_shared<State>();
    std::thread reader_;

    bool post_legacy(const Json& msg, std::string& err, const std::atomic<bool>* cancel, int timeout_ms) {
        std::string endpoint;
        {
            std::lock_guard<std::mutex> lk(state_->m);
            if (state_->ended) { err = "the event stream ended: " + state_->error; return false; }
            endpoint = state_->endpoint;
        }
        http::Request rq;
        rq.method = "POST";
        rq.url = endpoint;
        rq.headers = cfg_.headers;
        rq.headers.push_back({"Content-Type", "application/json"});
        rq.body = msg.dump();
        rq.cancel = cancel;
        rq.timeout_sec = timeout_ms > 0 ? (timeout_ms + 999) / 1000 : 0;
        http::Response r = http::perform(rq);
        if (r.cancelled) { err = "cancelled"; return false; }
        if (!r.error.empty()) { err = r.error; return false; }
        if (r.status < 200 || r.status >= 300) { err = "HTTP " + std::to_string(r.status); return false; }
        return true;
    }
};

#ifndef __SWITCH__
// A program on this computer, talking on its standard input and output.
class ProcessTransport : public Transport {
public:
    ProcessTransport(const ServerConfig& c, const std::string& cwd) : cfg_(c), cwd_(cwd) {}
    ~ProcessTransport() override { close(); }

    bool start(std::string& err) override {
        if (cfg_.command.empty()) { err = "no command"; return false; }
        int in[2], out[2], er[2], ex[2];
        if (pipe(in) || pipe(out) || pipe(er) || pipe(ex)) { err = strerror(errno); return false; }
        fcntl(ex[1], F_SETFD, FD_CLOEXEC);
        std::string dir = vfs::real(cwd_);
        pid_ = fork();
        if (pid_ < 0) { err = strerror(errno); return false; }
        if (pid_ == 0) {
            setsid();
            dup2(in[0], 0);
            dup2(out[1], 1);
            dup2(er[1], 2);
            for (int fd = 3; fd < 1024; fd++)
                if (fd != ex[1]) ::close(fd);
            if (!dir.empty() && chdir(dir.c_str()) != 0) {}
            for (const auto& kv : cfg_.environment) setenv(kv.first.c_str(), kv.second.c_str(), 1);
            std::vector<char*> argv;
            for (const auto& a : cfg_.command) argv.push_back(const_cast<char*>(a.c_str()));
            argv.push_back(nullptr);
            execvp(argv[0], argv.data());
            int e = errno;
            if (write(ex[1], &e, sizeof e) < 0) {}
            _exit(127);
        }
        ::close(in[0]);
        ::close(out[1]);
        ::close(er[1]);
        ::close(ex[1]);
        int e = 0;
        ssize_t got = read(ex[0], &e, sizeof e);
        ::close(ex[0]);
        to_ = in[1];
        signal(SIGPIPE, SIG_IGN);
        if (got == (ssize_t)sizeof e) {
            err = cfg_.command[0] + ": " + strerror(e);
            ::close(out[0]);
            ::close(er[0]);
            waitpid(pid_, nullptr, 0);
            pid_ = -1;
            return false;
        }
        lines_.deliver = on_message;
        auto closed = on_closed;
        reader_ = std::thread([this, fd = out[0], closed] {
            char buf[65536];
            ssize_t n;
            while ((n = read(fd, buf, sizeof buf)) > 0) lines_.feed(std::string(buf, (size_t)n));
            ::close(fd);
            if (!stopping_.load() && closed) closed("the server stopped");
        });
        errs_ = std::thread([this, fd = er[0]] {
            char buf[8192];
            ssize_t n;
            while ((n = read(fd, buf, sizeof buf)) > 0) {
                std::lock_guard<std::mutex> lk(log_m_);
                log_ = clip_log(log_ + std::string(buf, (size_t)n));
            }
            ::close(fd);
        });
        return true;
    }

    bool send(const Json& msg, std::string& err, const std::atomic<bool>*, int) override {
        std::string line = msg.dump() + "\n";
        std::lock_guard<std::mutex> lk(write_m_);
        size_t off = 0;
        while (off < line.size()) {
            ssize_t n = write(to_, line.data() + off, line.size() - off);
            if (n <= 0) { err = "the server stopped"; return false; }
            off += (size_t)n;
        }
        return true;
    }

    void close() override {
        if (stopping_.exchange(true)) return;
        if (to_ >= 0) ::close(to_);
        to_ = -1;
        if (pid_ > 0) {
            int st;
            bool done = false;
            for (int i = 0; i < 20 && !done; i++) {
                if (waitpid(pid_, &st, WNOHANG) == pid_) done = true;
                else usleep(50000);
            }
            if (!done) {
                kill(-pid_, SIGTERM);
                for (int i = 0; i < 20 && !done; i++) {
                    if (waitpid(pid_, &st, WNOHANG) == pid_) done = true;
                    else usleep(50000);
                }
            }
            if (!done) {
                kill(-pid_, SIGKILL);
                waitpid(pid_, &st, 0);
            }
            pid_ = -1;
        }
        if (reader_.joinable()) reader_.join();
        if (errs_.joinable()) errs_.join();
    }

    std::string log() override {
        std::lock_guard<std::mutex> lk(log_m_);
        return trim(log_ + lines_.text());
    }

private:
    ServerConfig cfg_;
    std::string cwd_;
    pid_t pid_ = -1;
    int to_ = -1;
    std::thread reader_, errs_;
    std::atomic<bool> stopping_{false};
    std::mutex write_m_, log_m_;
    std::string log_;
    LineSplitter lines_;
};
#endif

// A command run by nxsh on a terminal of its own (the console has no other
// processes): node, python3, lua and the rest read the terminal as stdin.
class NxshTransport : public Transport {
public:
    NxshTransport(const ServerConfig& c, const std::string& cwd) : cfg_(c), cwd_(cwd) {}
    ~NxshTransport() override { close(); }

    bool start(std::string& err) override {
        if (cfg_.command.empty()) { err = "no command"; return false; }
        auto sink = std::make_shared<Sink>();
        sink_ = sink;
        sink->lines.deliver = on_message;
        std::weak_ptr<Sink> weak = sink;
        tty_ = std::make_shared<nxsh::Tty>([weak](const std::string& s) {
            if (auto k = weak.lock()) k->lines.feed(s);
        });
        tty_->set_raw(true);
        std::string script;
        for (const auto& a : cfg_.command) script += (script.empty() ? "" : " ") + shell_quote(a);
        nxsh::Options opt;
        opt.cwd = cwd_;
        opt.env["HOME"] = vfs::home();
        for (const auto& kv : cfg_.environment) opt.env[kv.first] = kv.second;
        opt.timeout_ms = 0;
        opt.stack_size = 1024 * 1024;
        auto tty = tty_;
        auto closed = on_closed;
        std::string name = cfg_.name;
        pid_ = nxsh::add_daemon("mcp " + name, [tty] { tty->hangup(); });
        int pid = pid_;
        bool ok = platform::try_spawn_thread(
            [tty, opt, script, sink, closed, pid] {
                nxsh::interactive(*tty, opt, script);
                nxsh::remove_daemon(pid);
                sink->ended = true;
                if (!sink->stopping.load() && closed) closed("the server stopped");
            },
            opt.stack_size);
        if (!ok) {
            nxsh::remove_daemon(pid_);
            err = "no thread for the server";
            return false;
        }
        return true;
    }

    bool send(const Json& msg, std::string& err, const std::atomic<bool>*, int) override {
        auto sink = sink_;
        if (!tty_ || (sink && sink->ended.load()) || tty_->hung_up()) { err = "the server stopped"; return false; }
        tty_->input(msg.dump() + "\n");
        return true;
    }

    void close() override {
        if (auto s = sink_) s->stopping = true;
        if (tty_) tty_->hangup();
    }

    std::string log() override { return sink_ ? trim(sink_->lines.text()) : ""; }

private:
    struct Sink {
        LineSplitter lines;
        std::atomic<bool> ended{false}, stopping{false};
    };
    ServerConfig cfg_;
    std::string cwd_;
    std::shared_ptr<nxsh::Tty> tty_;
    std::shared_ptr<Sink> sink_;
    int pid_ = 0;
};

}  // namespace

// ── A client ─────────────────────────────────────────────────────────────────

class Client : public std::enable_shared_from_this<Client> {
    friend class Manager;
public:
    ServerConfig cfg;
    std::string cwd;
    std::function<void()> changed;
    std::shared_ptr<Manager::RequestFn> on_request;

    Status status() {
        std::lock_guard<std::mutex> lk(m_);
        Status s;
        s.name = cfg.name;
        s.type = cfg.type;
        s.target = cfg.target();
        s.status = !cfg.enabled ? "disabled" : state_;
        s.error = error_;
        s.server_name = server_name_;
        s.tools = (int)tools_.size();
        return s;
    }
    std::vector<ToolDef> tools() {
        std::lock_guard<std::mutex> lk(m_);
        return state_ == "connected" ? tools_ : std::vector<ToolDef>();
    }

    std::vector<Manager::Prompt> prompts() {
        std::lock_guard<std::mutex> lk(m_);
        return state_ == "connected" ? prompts_ : std::vector<Manager::Prompt>();
    }

    // Starts the server, says hello and lists its tools.
    void connect() {
        stop_transport();
        set_state("connecting", "");
        std::string err;
        std::shared_ptr<Transport> t;
        auto weak = std::weak_ptr<Client>(shared_from_this());
        auto on_msg = [weak](const Json& j) {
            if (auto c = weak.lock()) c->handle(j);
        };
        auto on_closed = [weak](const std::string& why) {
            if (auto c = weak.lock()) c->lost(why);
        };
        if (cfg.type == "remote") {
            auto h = std::make_shared<HttpTransport>(cfg);
            h->on_message = on_msg;
            h->on_closed = on_closed;
            t = h;
        } else {
#ifdef __SWITCH__
            t = std::make_shared<NxshTransport>(cfg, cwd);
#else
            if (cfg.nxsh) t = std::make_shared<NxshTransport>(cfg, cwd);
            else t = std::make_shared<ProcessTransport>(cfg, cwd);
#endif
            t->on_message = on_msg;
            t->on_closed = on_closed;
        }
        {
            std::lock_guard<std::mutex> lk(m_);
            transport_ = t;
            generation_++;
        }
        if (!t->start(err)) return fail(err, t);
        Json params = Json::object();
        params["protocolVersion"] = kProtocol;
        params["capabilities"] = Json::object();
        Json info = Json::object();
        info["name"] = "opencodenx";
        info["version"] = updater::current_version();
        params["clientInfo"] = info;
        Json result;
        bool ok = request("initialize", params, result, err, cfg.timeout_ms, nullptr);
        if (!ok && cfg.type == "remote") {
            // A server of the older kind answers the POST with 4xx: its events
            // come on a GET stream that names where to post.
            auto h = std::static_pointer_cast<HttpTransport>(t);
            long st = h->last_status();
            if (st == 400 || st == 404 || st == 405) {
                auto legacy = std::make_shared<HttpTransport>(cfg);
                legacy->on_message = on_msg;
                legacy->on_closed = on_closed;
                {
                    std::lock_guard<std::mutex> lk(m_);
                    transport_ = legacy;
                }
                h->close();
                std::string e2;
                if (legacy->start_legacy(e2, cfg.timeout_ms)) {
                    t = legacy;
                    err.clear();
                    ok = request("initialize", params, result, err, cfg.timeout_ms, nullptr);
                } else
                    err += "; as an HTTP + SSE server: " + e2;
            }
        }
        if (!ok) return fail(err, t);
        std::string proto = result["protocolVersion"].str(kProtocol);
        if (cfg.type == "remote") std::static_pointer_cast<HttpTransport>(t)->set_protocol(proto);
        {
            std::lock_guard<std::mutex> lk(m_);
            server_name_ = result["serverInfo"]["name"].str();
            has_tools_ = result["capabilities"].has("tools");
            caps_ = result["capabilities"];
        }
        Json note = Json::object();
        note["jsonrpc"] = "2.0";
        note["method"] = "notifications/initialized";
        t->send(note, err, nullptr, cfg.timeout_ms);
        err.clear();
        if (!list_tools(err)) return fail(err, t);
        list_prompts();
        set_state("connected", "");
    }

    void disconnect() {
        {
            std::lock_guard<std::mutex> lk(m_);
            state_ = "disconnected";
            error_.clear();
        }
        stop_transport();
        if (changed) changed();
    }
    void mark_connecting() {
        std::lock_guard<std::mutex> lk(m_);
        state_ = "connecting";
    }

    // The server's own name for a tool it has had, even while it restarts.
    bool knows(const std::string& id, std::string& name) {
        std::lock_guard<std::mutex> lk(m_);
        auto it = known_.find(id);
        if (it == known_.end()) return false;
        name = it->second;
        return true;
    }
    // Waits while it restarts; true once it is connected.
    bool wait_connected(int timeout_ms) {
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        std::unique_lock<std::mutex> lk(m_);
        while (state_ != "connected") {
            bool restarting = state_ == "connecting" || (state_ == "failed" && !restarts_.empty() && now_ms() - restarts_.back() < 2000);
            if (!restarting || std::chrono::steady_clock::now() > end) return false;
            cv_.wait_for(lk, std::chrono::milliseconds(100));
        }
        return true;
    }

    Json capabilities() {
        std::lock_guard<std::mutex> lk(m_);
        return state_ == "connected" && caps_.is_object() ? caps_ : Json::object();
    }
    bool notify(const std::string& method, const Json& params) {
        std::shared_ptr<Transport> t;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (state_ != "connected") return false;
            t = transport_;
        }
        if (!t) return false;
        Json note = Json::object();
        note["jsonrpc"] = "2.0";
        note["method"] = method;
        note["params"] = params;
        std::string err;
        return t->send(note, err, nullptr, 5000);
    }

    bool call(const std::string& tool, const Json& args, const std::atomic<bool>* cancel, int timeout_ms, CallResult& out,
              const Json& meta = Json()) {
        Json params = Json::object();
        params["name"] = tool;
        params["arguments"] = args.is_object() ? args : Json::object();
        if (meta.is_object()) params["_meta"] = meta;
        Json result;
        std::string err;
        if (!request("tools/call", params, result, err, timeout_ms, cancel)) {
            out.text = err;
            out.error = true;
            return false;
        }
        std::vector<std::string> texts;
        for (const auto& c : result["content"].elements()) {
            std::string type = c["type"].str();
            if (type == "text") texts.push_back(c["text"].str());
            else if (type == "image") out.images.push_back({c["mimeType"].str("image/png"), c["data"].str()});
            else if (type == "audio") texts.push_back("[audio: " + c["mimeType"].str("audio") + "]");
            else if (type == "resource") {
                const Json& r = c["resource"];
                if (r.has("text")) texts.push_back(r["text"].str());
                else texts.push_back("[resource " + r["uri"].str() + (r.has("mimeType") ? " (" + r["mimeType"].str() + ")" : "") + "]");
            } else if (type == "resource_link")
                texts.push_back("[" + c["name"].str(c["uri"].str()) + "](" + c["uri"].str() + ")");
        }
        if (texts.empty() && result.has("structuredContent")) texts.push_back(result["structuredContent"].dump());
        out.text = join(texts, "\n\n");
        out.error = result["isError"].boolean();
        return true;
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::shared_ptr<Transport> transport_;
    std::map<int64_t, Json> answers_;
    int64_t next_id_ = 1;
    uint64_t generation_ = 0;
    std::string state_ = "disconnected", error_, server_name_;
    bool has_tools_ = true;
    Json caps_;
    std::vector<ToolDef> tools_;
    std::vector<Manager::Prompt> prompts_;
    std::vector<int64_t> restarts_;
    std::map<std::string, std::string> known_;   // tool ids it had, kept while it restarts

    void stop_transport() {
        std::shared_ptr<Transport> t;
        {
            std::lock_guard<std::mutex> lk(m_);
            t.swap(transport_);
            generation_++;
            tools_.clear();
            cv_.notify_all();
        }
        if (t) t->close();
    }
    void set_state(const std::string& s, const std::string& e) {
        {
            std::lock_guard<std::mutex> lk(m_);
            state_ = s;
            error_ = e;
            cv_.notify_all();
        }
        if (changed) changed();
    }
    void fail(std::string err, const std::shared_ptr<Transport>& t) {
        std::string log = t ? t->log() : "";
        if (!log.empty()) {
            auto lines = split_lines(log);
            if (lines.size() > 6) lines.erase(lines.begin(), lines.end() - 6);
            err += "\n" + join(lines, "\n");
        }
        {
            std::lock_guard<std::mutex> lk(m_);
            if (transport_ == t) transport_.reset();
            tools_.clear();
        }
        if (t) t->close();
        set_state("failed", err);
    }
    void lost(const std::string& why) {
        std::string log;
        {
            std::lock_guard<std::mutex> lk(m_);
            if (state_ != "connected" && state_ != "connecting") return;
            if (transport_) log = transport_->log();
            cv_.notify_all();
        }
        std::string err = why;
        if (!log.empty()) {
            auto lines = split_lines(log);
            if (lines.size() > 6) lines.erase(lines.begin(), lines.end() - 6);
            err += "\n" + join(lines, "\n");
        }
        bool again = false;
        {
            std::lock_guard<std::mutex> lk(m_);
            tools_.clear();
            // A server that stops is started again, three times a minute at most.
            int64_t now = now_ms();
            restarts_.erase(std::remove_if(restarts_.begin(), restarts_.end(), [&](int64_t t) { return now - t > 60000; }), restarts_.end());
            if (restarts_.size() < 3) {
                restarts_.push_back(now);
                again = true;
            }
        }
        set_state("failed", err);
        if (again) {
            std::weak_ptr<Client> weak = shared_from_this();
            platform::spawn_thread([weak] {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                if (auto c = weak.lock()) {
                    {
                        std::lock_guard<std::mutex> lk(c->m_);
                        if (c->state_ != "failed") return;   // disconnected or restarted meanwhile
                    }
                    c->connect();
                }
            }, 512 * 1024);
        }
    }

    bool request(const std::string& method, const Json& params, Json& result, std::string& err, int timeout_ms,
                 const std::atomic<bool>* cancel) {
        std::shared_ptr<Transport> t;
        int64_t id;
        uint64_t gen;
        {
            std::lock_guard<std::mutex> lk(m_);
            t = transport_;
            id = next_id_++;
            gen = generation_;
        }
        if (!t) { err = "not connected"; return false; }
        Json msg = Json::object();
        msg["jsonrpc"] = "2.0";
        msg["id"] = (double)id;
        msg["method"] = method;
        msg["params"] = params;
        if (!t->send(msg, err, cancel, timeout_ms)) return false;
        auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms > 0 ? timeout_ms : 600000);
        std::unique_lock<std::mutex> lk(m_);
        while (true) {
            auto it = answers_.find(id);
            if (it != answers_.end()) {
                Json a = it->second;
                answers_.erase(it);
                if (a.has("error")) {
                    err = a["error"]["message"].str("error") + (a["error"].has("code") ? " (" + std::to_string(a["error"]["code"].integer()) + ")" : "");
                    return false;
                }
                result = a["result"];
                return true;
            }
            if (generation_ != gen || (state_ != "connected" && state_ != "connecting")) {
                err = error_.empty() ? "the server is not connected" : error_;
                return false;
            }
            if (cancel && cancel->load()) {
                lk.unlock();
                Json note = Json::object();
                note["jsonrpc"] = "2.0";
                note["method"] = "notifications/cancelled";
                Json p = Json::object();
                p["requestId"] = (double)id;
                note["params"] = p;
                std::string e;
                t->send(note, e, nullptr, 5000);
                err = "cancelled";
                return false;
            }
            if (std::chrono::steady_clock::now() > end) {
                err = method + ": the server did not answer in " + std::to_string((timeout_ms + 500) / 1000) + " s";
                return false;
            }
            cv_.wait_for(lk, std::chrono::milliseconds(200));
        }
    }

    bool list_tools(std::string& err) {
        std::vector<ToolDef> all;
        if (has_tools_) {
            std::string cursor;
            for (int page = 0; page < 50; page++) {
                Json params = Json::object();
                if (!cursor.empty()) params["cursor"] = cursor;
                Json result;
                if (!request("tools/list", params, result, err, cfg.timeout_ms, nullptr)) return false;
                for (const auto& t : result["tools"].elements()) {
                    ToolDef d;
                    d.server = cfg.name;
                    d.name = t["name"].str();
                    if (d.name.empty()) continue;
                    d.id = cfg.plain ? d.name : tool_id(cfg.name, d.name);
                    d.description = t["description"].str(t["title"].str());
                    d.schema = t["inputSchema"].is_object() ? t["inputSchema"] : Json::object().set("type", "object");
                    if (!d.schema.has("type")) d.schema["type"] = "object";
                    if (!d.schema.has("properties")) d.schema["properties"] = Json::object();
                    all.push_back(d);
                }
                cursor = result["nextCursor"].str();
                if (cursor.empty()) break;
            }
        }
        std::lock_guard<std::mutex> lk(m_);
        tools_ = all;
        known_.clear();
        for (const auto& t : all) known_[t.id] = t.name;
        return true;
    }

    // Its prompts; a server that fails to list them still has its tools.
    void list_prompts() {
        std::vector<Manager::Prompt> all;
        if (caps_has("prompts")) {
            std::string cursor, err;
            for (int page = 0; page < 20; page++) {
                Json params = Json::object(), result;
                if (!cursor.empty()) params["cursor"] = cursor;
                if (!request("prompts/list", params, result, err, cfg.timeout_ms, nullptr)) break;
                for (const auto& p : result["prompts"].elements()) {
                    Manager::Prompt d;
                    d.server = cfg.name;
                    d.name = p["name"].str();
                    d.description = p["description"].str(p["title"].str());
                    for (const auto& a : p["arguments"].elements()) d.args.push_back({a["name"].str(), a["required"].boolean()});
                    if (!d.name.empty()) all.push_back(d);
                }
                cursor = result["nextCursor"].str();
                if (cursor.empty()) break;
            }
        }
        std::lock_guard<std::mutex> lk(m_);
        prompts_ = all;
    }
    bool caps_has(const char* what) {
        std::lock_guard<std::mutex> lk(m_);
        return caps_.is_object() && caps_.has(what);
    }

    void handle(const Json& j) {
        std::string method = j["method"].str();
        if (method.empty() && j.has("id")) {   // an answer
            std::lock_guard<std::mutex> lk(m_);
            answers_[j["id"].integer(-1)] = j;
            cv_.notify_all();
            return;
        }
        if (method.empty()) return;
        if (j.has("id")) {   // the server asks something
            Json reply = Json::object();
            reply["jsonrpc"] = "2.0";
            reply["id"] = j["id"];
            Json res;
            std::string why;
            int handled = 0;
            if (method == "ping") reply["result"] = Json::object();
            else if (method == "roots/list") reply["result"] = Json::object().set("roots", Json::array());
            else if (on_request && *on_request && (handled = (*on_request)(method, j["params"], res, why)) != 0) {
                if (handled > 0) reply["result"] = res.is_null() ? Json::object() : res;
                else reply["error"] = Json::object().set("code", -32000.0).set("message", why);
            } else {
                Json e = Json::object();
                e["code"] = -32601.0;
                e["message"] = "OpenCodeNX does not offer " + method;
                reply["error"] = e;
            }
            std::shared_ptr<Transport> t;
            {
                std::lock_guard<std::mutex> lk(m_);
                t = transport_;
            }
            if (t) {
                // Not on this thread: an HTTP answer may be read inside send().
                platform::spawn_thread([t, reply] {
                    std::string e;
                    t->send(reply, e, nullptr, 15000);
                }, 256 * 1024);
            }
            return;
        }
        if (method == "notifications/tools/list_changed") {
            std::weak_ptr<Client> weak = shared_from_this();
            platform::spawn_thread([weak] {
                auto c = weak.lock();
                if (!c) return;
                std::string err;
                if (c->list_tools(err) && c->changed) c->changed();
            }, 256 * 1024);
        } else if (method == "notifications/prompts/list_changed") {
            std::weak_ptr<Client> weak = shared_from_this();
            platform::spawn_thread([weak] {
                auto c = weak.lock();
                if (!c) return;
                c->list_prompts();
                if (c->changed) c->changed();
            }, 256 * 1024);
        }
    }
};

// ── The config ───────────────────────────────────────────────────────────────

std::string tool_id(const std::string& server, const std::string& tool) {
    auto clean = [](const std::string& s) {
        std::string o;
        for (char c : s) o += (isalnum((unsigned char)c) || c == '_' || c == '-') ? c : '_';
        return o;
    };
    return clean(server) + "_" + clean(tool);
}

bool Manager::list_resources(const std::string& name, bool templates, std::vector<Json>& out, std::string& err, const std::atomic<bool>* cancel) {
    std::string cursor;
    for (int page = 0; page < 20 && !(cancel && cancel->load()); page++) {
        Json params = Json::object(), res;
        if (!cursor.empty()) params["cursor"] = cursor;
        if (!request(name, templates ? "resources/templates/list" : "resources/list", params, res, err, 30000, cancel)) return false;
        for (const auto& x : res[templates ? "resourceTemplates" : "resources"].elements()) {
            std::string uri = x[templates ? "uriTemplate" : "uri"].str();
            if (!uri.empty() && !starts_with(uri, "ui://")) out.push_back(x);
        }
        cursor = res["nextCursor"].str();
        if (cursor.empty()) break;
    }
    return true;
}

bool ServerConfig::from_json(const std::string& name, const Json& j, ServerConfig& out, std::string* err) {
    out = ServerConfig();
    out.name = name;
    if (!j.is_object()) { if (err) *err = "mcp." + name + " is not an object"; return false; }
    out.type = j["type"].str(j.has("url") ? "remote" : "local");
    out.enabled = j["enabled"].boolean(true);
    out.nxsh = j["nxsh"].boolean(false);
    out.plain = j["_plain"].boolean(false);
    if (j.has("timeout")) out.timeout_ms = (int)std::clamp<int64_t>(j["timeout"].integer(30000), 1000, 600000);
    if (out.type == "remote") {
        out.url = trim(j["url"].str());
        if (!starts_with(out.url, "http://") && !starts_with(out.url, "https://")) {
            if (err) *err = "mcp." + name + ": a remote server needs an http(s) url";
            return false;
        }
        for (const auto& kv : j["headers"].items())
            if (kv.second.is_string()) out.headers.push_back({kv.first, kv.second.str()});
        return true;
    }
    if (out.type != "local") { if (err) *err = "mcp." + name + ": type is local or remote"; return false; }
    if (j["command"].is_string()) out.command = {j["command"].str()};
    else
        for (const auto& a : j["command"].elements()) out.command.push_back(a.str());
    for (const auto& a : j["args"].elements()) out.command.push_back(a.str());   // Claude's form
    if (out.command.empty() || out.command[0].empty()) { if (err) *err = "mcp." + name + ": a local server needs a command"; return false; }
    const Json& env = j.has("environment") ? j["environment"] : j["env"];
    for (const auto& kv : env.items())
        if (kv.second.is_string()) out.environment[kv.first] = kv.second.str();
    return true;
}

std::string ServerConfig::target() const {
    if (type == "remote") return url;
    std::string s;
    for (const auto& a : command) s += (s.empty() ? "" : " ") + shell_quote(a);
    return s;
}

Json Status::to_json() const {
    Json j = Json::object();
    j["name"] = name;
    j["type"] = type;
    j["status"] = status;
    if (!error.empty()) j["error"] = error;
    j["target"] = target;
    j["tools"] = (double)tools;
    if (!server_name.empty()) j["server"] = server_name;
    return j;
}

// ── The manager ──────────────────────────────────────────────────────────────

Manager::Manager() = default;
Manager::~Manager() { shutdown(); }

void Manager::start(const std::shared_ptr<Client>& c) {
    c->mark_connecting();
    platform::spawn_thread([c] { c->connect(); }, 512 * 1024);
}

void Manager::configure(const Json& mcp, const std::string& cwd) {
    std::vector<std::shared_ptr<Client>> stop, go;
    {
        std::lock_guard<std::mutex> lk(m_);
        cwd_ = cwd;
        std::map<std::string, bool> seen;
        for (const auto& kv : mcp.items()) {
            ServerConfig sc;
            std::string err;
            bool ok = ServerConfig::from_json(kv.first, kv.second, sc, &err);
            std::string fp = kv.second.dump() + "\n" + cwd;
            seen[kv.first] = true;
            auto it = clients_.find(kv.first);
            if (it != clients_.end() && fingerprints_[kv.first] == fp) continue;
            if (it != clients_.end()) {
                stop.push_back(it->second);
                clients_.erase(it);
            }
            auto c = std::make_shared<Client>();
            c->cfg = sc;
            if (!ok) {
                c->cfg.name = kv.first;
                c->cfg.enabled = true;
            }
            c->cwd = cwd;
            c->on_request = request_fn_;
            std::string name = kv.first;
            std::weak_ptr<Notify> weak = notify_;
            c->changed = [weak, name] {
                auto n = weak.lock();
                if (!n) return;
                std::function<void(const std::string&)> fn;
                {
                    std::lock_guard<std::mutex> l(n->m);
                    fn = n->fn;
                }
                if (fn) fn(name);
            };
            clients_[kv.first] = c;
            fingerprints_[kv.first] = fp;
            if (!ok) {   // shown as failed, with what is wrong in the config
                bad_[kv.first] = err;
                continue;
            }
            bad_.erase(kv.first);
            if (sc.enabled) go.push_back(c);
        }
        for (auto it = clients_.begin(); it != clients_.end();) {
            if (!seen.count(it->first)) {
                stop.push_back(it->second);
                fingerprints_.erase(it->first);
                bad_.erase(it->first);
                it = clients_.erase(it);
            } else
                ++it;
        }
    }
    for (auto& c : stop) {
        auto keep = c;
        platform::spawn_thread([keep] { keep->disconnect(); }, 256 * 1024);
    }
    for (auto& c : go) start(c);
}

void Manager::wait_ready(int timeout_ms) {
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < end) {
        bool busy = false;
        for (const auto& s : status())
            if (s.status == "connecting") busy = true;
        if (!busy) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

std::vector<ToolDef> Manager::tools() {
    std::vector<std::shared_ptr<Client>> cs;
    {
        std::lock_guard<std::mutex> lk(m_);
        for (auto& kv : clients_) cs.push_back(kv.second);
    }
    std::vector<ToolDef> out;
    for (auto& c : cs)
        for (auto& t : c->tools()) out.push_back(t);
    return out;
}

bool Manager::find(const std::string& id, ToolDef& out) {
    for (auto& t : tools())
        if (t.id == id) {
            out = t;
            return true;
        }
    // A server that stopped a moment ago is starting again: wait for it.
    std::vector<std::shared_ptr<Client>> cs;
    {
        std::lock_guard<std::mutex> lk(m_);
        for (auto& kv : clients_) cs.push_back(kv.second);
    }
    for (auto& c : cs) {
        std::string name;
        if (!c->knows(id, name) || !c->wait_connected(c->cfg.timeout_ms)) continue;
        for (auto& t : c->tools())
            if (t.id == id) {
                out = t;
                return true;
            }
    }
    return false;
}

bool Manager::call(const std::string& id, const Json& args, const std::atomic<bool>* cancel, int timeout_ms, CallResult& out,
                   const Json& meta) {
    std::vector<std::shared_ptr<Client>> cs;
    {
        std::lock_guard<std::mutex> lk(m_);
        for (auto& kv : clients_) cs.push_back(kv.second);
    }
    for (auto& c : cs) {
        std::string name;
        if (!c->knows(id, name)) continue;
        // A server that stopped a moment ago is starting again: wait for it.
        if (!c->wait_connected(c->cfg.timeout_ms)) {
            Status st = c->status();
            out.text = "The MCP server " + st.name + " is " + st.status + (st.error.empty() ? "" : ": " + st.error);
            out.error = true;
            return false;
        }
        return c->call(name, args, cancel, timeout_ms, out, meta);
    }
    out.text = "No connected MCP server has the tool " + id;
    out.error = true;
    return false;
}

bool Manager::request(const std::string& name, const std::string& method, const Json& params, Json& result, std::string& err,
                      int timeout_ms, const std::atomic<bool>* cancel) {
    std::shared_ptr<Client> c;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = clients_.find(name);
        if (it != clients_.end()) c = it->second;
    }
    if (!c) { err = "no server " + name; return false; }
    if (!c->wait_connected(c->cfg.timeout_ms)) { err = "the server " + name + " is not connected"; return false; }
    return c->request(method, params, result, err, timeout_ms, cancel);
}

std::string Manager::Prompt::command() const {
    std::string out;
    for (const std::string& part : {server, std::string(":"), name})
        for (char c : part) out += isalnum((unsigned char)c) || c == '_' || c == '-' || (c == ':' && part == ":") ? c : '_';
    return out;
}

std::vector<Manager::Prompt> Manager::prompts() {
    std::vector<std::shared_ptr<Client>> cs;
    {
        std::lock_guard<std::mutex> lk(m_);
        for (auto& kv : clients_) cs.push_back(kv.second);
    }
    std::vector<Prompt> out;
    for (auto& c : cs)
        for (auto& p : c->prompts()) out.push_back(p);
    return out;
}

bool Manager::prompt_text(const Prompt& p, const std::vector<std::string>& argv, std::string& text, std::string& err) {
    Json args = Json::object();
    for (size_t i = 0; i < p.args.size(); i++) {
        std::string v;
        for (size_t k = i; k < argv.size() && (k == i || i + 1 == p.args.size()); k++) v += (k == i ? "" : " ") + argv[k];
        if (!v.empty()) args[p.args[i].first] = v;
        else if (p.args[i].second) { err = "/" + p.command() + " needs " + p.args[i].first; return false; }
    }
    Json result;
    if (!request(p.server, "prompts/get", Json::object().set("name", p.name).set("arguments", args), result, err, 30000)) return false;
    std::vector<std::string> texts;
    for (const auto& m : result["messages"].elements()) {
        const Json& c = m["content"];
        std::string t = c["type"].str() == "text" ? c["text"].str() : c["type"].str() == "resource" ? c["resource"]["text"].str() : "";
        if (!t.empty()) texts.push_back(t);
    }
    text = join(texts, "\n");
    if (text.empty()) { err = "the prompt " + p.name + " of " + p.server + " came back empty"; return false; }
    return true;
}

bool Manager::has_resources() {
    for (const auto& s : status())
        if (s.status == "connected" && capabilities(s.name).has("resources")) return true;
    return false;
}

bool Manager::notify(const std::string& name, const std::string& method, const Json& params) {
    std::shared_ptr<Client> c;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = clients_.find(name);
        if (it != clients_.end()) c = it->second;
    }
    return c && c->notify(method, params);
}

Json Manager::capabilities(const std::string& name) {
    std::shared_ptr<Client> c;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = clients_.find(name);
        if (it != clients_.end()) c = it->second;
    }
    return c ? c->capabilities() : Json::object();
}

void Manager::on_request(RequestFn fn) { *request_fn_ = std::move(fn); }

std::vector<Status> Manager::status() {
    std::vector<std::pair<std::shared_ptr<Client>, std::string>> cs;
    {
        std::lock_guard<std::mutex> lk(m_);
        for (auto& kv : clients_) cs.push_back({kv.second, bad_.count(kv.first) ? bad_[kv.first] : ""});
    }
    std::vector<Status> out;
    for (auto& c : cs) {
        Status s = c.first->status();
        if (!c.second.empty()) {
            s.status = "failed";
            s.error = c.second;
        }
        out.push_back(s);
    }
    return out;
}

bool Manager::status(const std::string& name, Status& out) {
    for (auto& s : status())
        if (s.name == name) {
            out = s;
            return true;
        }
    return false;
}

bool Manager::connect(const std::string& name) {
    std::shared_ptr<Client> c;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = clients_.find(name);
        if (it == clients_.end() || bad_.count(name)) return false;
        c = it->second;
    }
    c->cfg.enabled = true;
    start(c);
    return true;
}

bool Manager::disconnect(const std::string& name) {
    std::shared_ptr<Client> c;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = clients_.find(name);
        if (it == clients_.end()) return false;
        c = it->second;
    }
    c->disconnect();
    return true;
}

void Manager::on_change(std::function<void(const std::string&)> fn) {
    std::lock_guard<std::mutex> lk(notify_->m);
    notify_->fn = std::move(fn);
}

void Manager::shutdown() {
    {
        std::lock_guard<std::mutex> lk(notify_->m);
        notify_->fn = nullptr;
    }
    std::map<std::string, std::shared_ptr<Client>> cs;
    {
        std::lock_guard<std::mutex> lk(m_);
        cs.swap(clients_);
        fingerprints_.clear();
        bad_.clear();
    }
    for (auto& kv : cs) kv.second->disconnect();
}

}  // namespace oc::mcp
