// pty.cpp — see pty.hpp.
#include "pty.hpp"

#include <chrono>
#include <condition_variable>

#include "nxsh.hpp"
#include "nxsh_tty.hpp"
#include "platform/platform.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::pty {

namespace {

const size_t kBacklog = 256 * 1024;   // what a page that connects again sees

// Whole UTF-8 characters from what came so far (WebSocket text must be
// valid UTF-8): bad bytes become U+FFFD, and an unfinished character stays
// in `pending` for the next piece.
std::string take_utf8(std::string& pending) {
    std::string out;
    size_t i = 0;
    while (i < pending.size()) {
        unsigned char c = pending[i];
        size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (n == 0) {
            out += "\xef\xbf\xbd";
            i++;
            continue;
        }
        size_t k = 1;
        while (k < n && i + k < pending.size() && ((unsigned char)pending[i + k] & 0xc0) == 0x80) k++;
        if (k < n) {
            if (i + k == pending.size()) break;   // the rest is still coming
            out += "\xef\xbf\xbd";
            i += k;
            continue;
        }
        out.append(pending, i, n);
        i += n;
    }
    pending.erase(0, i);
    return out;
}

bool is_shell(const std::string& cmd) {
    std::string b = vfs::basename(cmd);
    return b == "bash" || b == "sh" || b == "nxsh" || b == "zsh" || b == "dash" || b == "ash";
}

}  // namespace

struct Terminal {
    Info info;
    std::unique_ptr<nxsh::Tty> tty;
    std::mutex m;
    std::string backlog, pending;
    struct Conn {
        std::function<void(const std::string&)> data;
        std::function<void()> close;
    };
    std::map<int, Conn> conns;
    int next_conn = 1;
    bool ended = false;

    void output(const std::string& s) {
        std::lock_guard<std::mutex> lk(m);
        pending += s;
        std::string text = take_utf8(pending);
        if (text.empty()) return;
        backlog += text;
        if (backlog.size() > kBacklog) {
            size_t cut = backlog.size() - kBacklog;
            while (cut < backlog.size() && ((unsigned char)backlog[cut] & 0xc0) == 0x80) cut++;
            backlog.erase(0, cut);
        }
        for (auto& c : conns) c.second.data(text);
    }
    void end() {
        std::map<int, Conn> cs;
        {
            std::lock_guard<std::mutex> lk(m);
            if (ended) return;
            ended = true;
            cs.swap(conns);
        }
        for (auto& c : cs)
            if (c.second.close) c.second.close();
    }
};

Json Info::to_json() const {
    Json a = Json::array();
    for (auto& s : args) a.push_back(s);
    return Json::object()
        .set("id", id)
        .set("title", title)
        .set("command", command)
        .set("args", a)
        .set("cwd", cwd)
        .set("status", running ? "running" : "exited")
        .set("pid", pid);
}

Manager::Manager(std::function<void(const std::string&, Json)> emit, std::string cwd)
    : emit_(std::move(emit)), cwd_(std::move(cwd)) {}

Manager::~Manager() { close(-1); }

bool Manager::close(int timeout_ms) {
    std::vector<std::shared_ptr<Terminal>> all;
    {
        std::lock_guard<std::mutex> lk(m_);
        closing_ = true;
        for (auto& kv : terms_) all.push_back(kv.second);
    }
    for (auto& t : all) {
        t->tty->hangup();
        t->end();
    }
    std::unique_lock<std::mutex> lk(m_);
    auto ended = [&] { return live_ == 0; };
    if (timeout_ms < 0) live_cv_.wait(lk, ended);
    else live_cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), ended);
    return live_ == 0;
}

Info Manager::create(const Json& body) {
    auto t = std::make_shared<Terminal>();
    Info& in = t->info;
    in.id = new_id("pty");
    in.command = body["command"].str();
    for (auto& a : body["args"].elements())
        if (a.is_string()) in.args.push_back(a.str());
    if (in.command.empty()) in.command = "/bin/bash";
    std::string cwd = body["cwd"].str();
    in.cwd = !cwd.empty() && vfs::is_dir(vfs::normalize(cwd_, cwd)) ? vfs::normalize(cwd_, cwd) : cwd_;
    in.title = body["title"].str();
    if (in.title.empty()) in.title = "Terminal " + in.id.substr(in.id.size() > 4 ? in.id.size() - 4 : 0);
    std::weak_ptr<Terminal> weak = t;
    t->tty = std::make_unique<nxsh::Tty>([weak](const std::string& s) {
        if (auto tt = weak.lock()) tt->output(s);
    });
    in.pid = nxsh::add_daemon(vfs::basename(in.command), [weak] {
        if (auto tt = weak.lock()) tt->tty->hangup();
    });

    nxsh::Options opt;
    opt.cwd = in.cwd;
    opt.env["HOME"] = vfs::home();
    opt.env["OPENCODE_TERMINAL"] = "1";
    for (auto& kv : body["env"].items())
        if (kv.second.is_string()) opt.env[kv.first] = kv.second.str();
    opt.env["TERM"] = "xterm-256color";
    // Anything but a shell runs once, as bash -c would.
    std::string script;
    if (!is_shell(in.command)) {
        script = shell_quote(in.command);
        for (auto& a : in.args) script += " " + shell_quote(a);
    }
    opt.stack_size = 1024 * 1024;
    {
        std::lock_guard<std::mutex> lk(m_);
        terms_[in.id] = t;
        live_++;
    }
    Info copy = in;
    platform::spawn_thread(
        [this, t, opt, script] {
            int code = nxsh::interactive(*t->tty, opt, script);
            nxsh::remove_daemon(t->info.pid);
            t->end();
            finished(t->info.id, code);
            std::lock_guard<std::mutex> lk(m_);   // the manager is not used after this
            live_--;
            live_cv_.notify_all();
        },
        opt.stack_size);
    emit_("pty.created", Json::object().set("info", copy.to_json()));
    return copy;
}

void Manager::finished(const std::string& id, int code) {
    {
        std::lock_guard<std::mutex> lk(m_);
        if (closing_) return;
        auto it = terms_.find(id);
        if (it != terms_.end()) {
            it->second->info.running = false;
            terms_.erase(it);   // as OpenCode: an ended terminal leaves the list
        }
    }
    emit_("pty.exited", Json::object().set("id", id).set("exitCode", code));
}

std::vector<Info> Manager::list() {
    std::lock_guard<std::mutex> lk(m_);
    std::vector<Info> out;
    for (auto& kv : terms_) out.push_back(kv.second->info);
    return out;
}

bool Manager::get(const std::string& id, Info& out) {
    std::lock_guard<std::mutex> lk(m_);
    auto it = terms_.find(id);
    if (it == terms_.end()) return false;
    out = it->second->info;
    return true;
}

bool Manager::update(const std::string& id, const Json& body, Info& out) {
    std::shared_ptr<Terminal> t;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = terms_.find(id);
        if (it == terms_.end()) return false;
        t = it->second;
        if (body["title"].is_string() && !body["title"].str().empty()) t->info.title = body["title"].str();
        out = t->info;
    }
    const Json& size = body["size"];
    if (size.is_object()) {
        int rows = (int)size["rows"].integer(0), cols = (int)size["cols"].integer(0);
        if (rows > 0 && cols > 0 && rows < 1000 && cols < 1000) t->tty->resize(rows, cols);
    }
    emit_("pty.updated", Json::object().set("info", out.to_json()));
    return true;
}

bool Manager::remove(const std::string& id) {
    std::shared_ptr<Terminal> t;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = terms_.find(id);
        if (it == terms_.end()) return false;
        t = it->second;
        terms_.erase(it);
    }
    t->tty->hangup();
    t->end();
    emit_("pty.deleted", Json::object().set("id", id));
    return true;
}

int Manager::connect(const std::string& id, std::function<void(const std::string&)> on_data,
                     std::function<void()> on_close, std::string* backlog) {
    std::shared_ptr<Terminal> t;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = terms_.find(id);
        if (it == terms_.end()) return 0;
        t = it->second;
    }
    std::lock_guard<std::mutex> lk(t->m);
    if (t->ended) return 0;
    if (backlog) *backlog = t->backlog;
    int n = t->next_conn++;
    t->conns[n] = {std::move(on_data), std::move(on_close)};
    return n;
}

void Manager::disconnect(const std::string& id, int conn) {
    std::shared_ptr<Terminal> t;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = terms_.find(id);
        if (it == terms_.end()) return;
        t = it->second;
    }
    std::lock_guard<std::mutex> lk(t->m);
    t->conns.erase(conn);
}

void Manager::input(const std::string& id, const std::string& keys) {
    std::shared_ptr<Terminal> t;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto it = terms_.find(id);
        if (it == terms_.end()) return;
        t = it->second;
    }
    t->tty->input(keys);
}

}  // namespace oc::pty
