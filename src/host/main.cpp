// main.cpp — `opencodenx`, the host (Linux/macOS) command line. It runs the
// same engine as the console against a sandbox folder that stands in for the
// SD card, so the agent can be developed and tested on a PC.
//
//   opencodenx run "message"     one prompt, streamed to the terminal
//   opencodenx chat              interactive session (slash commands, !shell)
//   opencodenx serve             HTTP API + WebUI
//   opencodenx models            providers and models
//   opencodenx sessions          saved sessions
//   opencodenx sh "script"       run nxsh directly
//   opencodenx term              nxsh's interactive shell on this terminal
//   opencodenx runner [CODE]     pair this PC with a console and run its agent's commands
//   opencodenx auth set <provider> <key>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>

#include "core/catalog.hpp"
#include "core/zip.hpp"
#include "core/engine.hpp"
#include "core/http.hpp"
#include "core/screenshot.hpp"
#include "core/nxsh.hpp"
#include "core/nxsh_tty.hpp"
#include "core/runner.hpp"
#include "core/util.hpp"
#include "core/vfs.hpp"
#include "platform/platform.hpp"
#include "server/server.hpp"
#include "../sysmodule/source/backend_fake.hpp"

using namespace oc;

namespace {

bool g_color = isatty(1);
bool g_show_thinking = false;
std::atomic<bool> g_interrupt{false};

const char* C(const char* code) { return g_color ? code : ""; }
#define DIM C("\033[2m")
#define BOLD C("\033[1m")
#define RED C("\033[31m")
#define GREEN C("\033[32m")
#define YELLOW C("\033[33m")
#define CYAN C("\033[36m")
#define RESET C("\033[0m")

struct Options {
    std::string root = "./sdcard";
    std::string data = "/switch/OpenCodeNX";
    std::string model, agent, session;
    bool cont = false;
    bool yes = false;
    bool json = false;
    int port = 4096;
    std::string password;
    bool no_pairing = false;
    std::string places;
    std::string variant;
    std::vector<std::string> args;
};

void usage() {
    printf("OpenCodeNX %s — the OpenCode-style agent for the Nintendo Switch (host build)\n\n", APP_VERSION);
    printf("Usage: opencodenx [options] <command> [args]\n\n"
           "Commands:\n"
           "  run <message>          send one prompt and stream the answer\n"
           "  chat                   interactive session (/help for commands)\n"
           "  serve                  start the HTTP API and WebUI\n"
           "  models [--all]         list usable providers and models (--all: the whole catalog)\n"
           "  models refresh         download models.dev and OpenCode Zen's list to the SD card\n"
           "  models build FILE      download them and write the catalog shipped in romfs\n"
           "  sessions               list saved sessions\n"
           "  export <session>       print a session as Markdown\n"
           "  sh <script>            run a script in nxsh\n"
           "  tool NAME JSON...      run a tool directly, once per JSON argument\n"
           "  screenshot URL --out F a page as Chrome on this PC shows it (the browser tool's\n"
           "                         screenshots, through a paired PC)\n"
           "  mcp                    the MCP servers of the config, their state and tools\n"
           "  show URL [--until P]   a Chrome window for the user (sign-ins, captchas); its\n"
           "                         cookies come back to the browser tool when it ends\n"
           "  term                   nxsh's interactive shell, as the WebUI's terminal runs it\n"
           "  runner [URL | CODE]    pair this PC with a console (the URL or code in its Settings ›\n"
           "                         Phone & PC) and run the commands its agent sends, syncing\n"
           "                         folders under ~/OpenCodeNX (--workspace DIR, --name NAME, --forget)\n"
           "  console-sim            a pretend console: the OpenCodeNX sysmodule's API\n"
           "                         over a simulated game, on --port (default 4097), set up\n"
           "                         as this --root's console control (and its page for when the app\n"
           "                         is closed, with \"web\": {\"on\": true, \"port\": N} in console-control.json)\n"
           "  auth set <provider> <key> | auth rm <provider>\n\n"
           "Options:\n"
           "  --root DIR             folder used as the SD card (default ./sdcard)\n"
           "  -m, --model P/M        model, e.g. deepseek/deepseek-chat\n"
           "  --variant NAME         model variant: how much it reasons (low, high, max...; see /effort)\n"
           "  --agent NAME           build, plan or a custom agent\n"
           "  -s, --session ID       continue this session\n"
           "  -c, --continue         continue the most recent session\n"
           "  -y, --yes              approve every permission request\n"
           "  --thinking             show reasoning\n"
           "  --json                 print events as JSON lines (run)\n"
           "  --port N               server port (serve, default 4096)\n"
           "  --password PW          server password\n"
           "  --no-pairing           serve without sign-in (anyone on the network can use it)\n"
           "  --places DIR           show DIR's folders as the console's /@ places (a preview)\n");
}

// Events are queued and printed by the main thread.
struct Printer {
    std::mutex mu;
    std::deque<Event> events;
    std::map<std::string, std::string> tool_state;   // part id -> printed status
    std::set<std::string> reasoning_parts;
    bool in_reasoning = false;
    bool line_open = false;
    std::string session;
    bool json = false;

    void push(const Event& e) {
        std::lock_guard<std::mutex> g(mu);
        events.push_back(e);
    }

    void drain() {
        std::deque<Event> batch;
        {
            std::lock_guard<std::mutex> g(mu);
            batch.swap(events);
        }
        for (const auto& e : batch) print(e);
        fflush(stdout);
    }

    bool mine(const Json& p) const {
        std::string sid = p["sessionID"].str(p["part"]["sessionID"].str(p["info"]["sessionID"].str()));
        return session.empty() || sid == session;
    }

    void end_reasoning() {
        if (in_reasoning) {
            printf("%s\n", RESET);
            in_reasoning = false;
        }
    }

    void print(const Event& e) {
        if (json) {
            printf("%s\n", e.to_json().dump().c_str());
            return;
        }
        const Json& p = e.properties;
        if (e.type == "message.part.delta") {
            if (!mine(p)) return;
            bool reasoning = reasoning_parts.count(p["partID"].str()) > 0;
            if (reasoning) {
                if (!g_show_thinking) return;
                if (!in_reasoning) { printf("%s", DIM); in_reasoning = true; }
            } else end_reasoning();
            const std::string& d = p["delta"].string_ref();
            if (d.empty()) return;
            printf("%s", d.c_str());
            line_open = d.back() != '\n';
            return;
        }
        if (e.type == "message.part.updated") {
            const Json& part = p["part"];
            if (!mine(p)) return;
            if (part["type"].str() == "reasoning") reasoning_parts.insert(part["id"].str());
            if (part["type"].str() != "tool") return;
            std::string id = part["id"].str();
            std::string status = part["state"]["status"].str();
            if (tool_state[id] == status) return;
            tool_state[id] = status;
            end_reasoning();
            if (line_open) { printf("\n"); line_open = false; }
            std::string title = part["state"]["title"].str();
            std::string tool = part["tool"].str();
            if (status == "running") printf("%s→ %s%s %s%s\n", CYAN, tool.c_str(), RESET, title.c_str(), RESET);
            else if (status == "completed") {
                std::string out = part["state"]["output"].str();
                std::string first = trim(out.substr(0, out.find('\n')));
                if (tool == "edit" || tool == "write" || tool == "patch") {
                    std::string diff = part["state"]["metadata"]["diff"].str();
                    if (!diff.empty()) {
                        for (const auto& l : split_lines(utf8_truncate(diff, 4000))) {
                            const char* col = starts_with(l, "+") && !starts_with(l, "+++") ? GREEN : starts_with(l, "-") && !starts_with(l, "---") ? RED : DIM;
                            printf("  %s%s%s\n", col, l.c_str(), RESET);
                        }
                    }
                }
                printf("  %s✓ %s%s\n", GREEN, utf8_truncate(first, 160).c_str(), RESET);
            } else if (status == "error") {
                std::string err = part["state"]["error"].str();
                printf("  %s✗ %s%s\n", RED, utf8_truncate(err.substr(0, err.find('\n')), 200).c_str(), RESET);
            }
            return;
        }
        if (e.type == "message.updated") {
            const Json& info = p["info"];
            if (!mine(p)) return;
            if (!info["error"].str().empty() && info["error"].str() != "Aborted") {
                end_reasoning();
                printf("\n%sError: %s%s\n", RED, info["error"].str().c_str(), RESET);
            }
            return;
        }
        if (e.type == "session.status" && mine(p) && p["status"].str() == "retry") {
            printf("\n%s(retrying, attempt %d: %s)%s\n", YELLOW, (int)p["attempt"].integer(), p["message"].str().c_str(), RESET);
            return;
        }
        if (e.type == "session.compacted" && mine(p)) {
            printf("\n%s(conversation compacted)%s\n", DIM, RESET);
            return;
        }
        if (e.type == "todo.updated" && mine(p)) {
            end_reasoning();
            printf("%sTodos:%s\n", BOLD, RESET);
            for (const auto& t : p["todos"].elements()) {
                std::string st = t["status"].str();
                const char* box = st == "completed" ? "[x]" : st == "in_progress" ? "[~]" : st == "cancelled" ? "[-]" : "[ ]";
                printf("  %s %s\n", box, t["content"].str().c_str());
            }
        }
    }
};

std::string read_line(const char* prompt) {
    printf("%s", prompt);
    fflush(stdout);
    std::string line;
    if (!std::getline(std::cin, line)) return "\x04";
    return line;
}

// Answers this session's permission requests and questions from the terminal.
// A prompt from a sub-agent counts as this session's; one from another session
// (an automation, the WebUI) is left for whoever owns that session.
void handle_requests(Engine& eng, Printer& pr, const std::string& sid, bool yes) {
    std::string here = eng.root_session(sid);
    for (const auto& req : eng.pending_permissions()) {
        if (eng.root_session(req.session_id) != here) continue;
        pr.drain();
        pr.end_reasoning();
        if (pr.line_open) { printf("\n"); pr.line_open = false; }
        if (yes) { eng.reply_permission(req.id, "once"); continue; }
        printf("%s? Permission: %s%s\n", YELLOW, req.title.c_str(), RESET);
        std::string diff = req.metadata["diff"].str();
        if (!diff.empty()) printf("%s%s%s\n", DIM, utf8_truncate(diff, 3000).c_str(), RESET);
        if (!isatty(0)) {
            printf("  (not a terminal: rejected; use --yes to approve)\n");
            eng.reply_permission(req.id, "reject");
            continue;
        }
        std::string a = read_line("  [y] once  [a] always  [n] reject  [m] reject with message > ");
        a = to_lower(trim(a));
        if (a == "y" || a == "yes" || a.empty()) eng.reply_permission(req.id, "once");
        else if (a == "a" || a == "always") eng.reply_permission(req.id, "always");
        else if (a == "m") eng.reply_permission(req.id, "reject", read_line("  message > "));
        else eng.reply_permission(req.id, "reject");
    }
    for (const auto& q : eng.pending_questions()) {
        if (eng.root_session(q.session_id) != here) continue;
        pr.drain();
        if (pr.line_open) { printf("\n"); pr.line_open = false; }
        Json answers = Json::array();
        bool dismissed = false;
        for (const auto& item : q.questions.elements()) {
            printf("%s? %s%s\n", YELLOW, item["question"].str().c_str(), RESET);
            int i = 1;
            for (const auto& o : item["options"].elements()) {
                printf("  %d) %s%s%s\n", i++, o["label"].str().c_str(), o["description"].str().empty() ? "" : " — ",
                       o["description"].str().c_str());
            }
            Json picked = Json::array();
            if (!isatty(0) || yes) {
                if (item["options"].size() > 0) picked.push_back(item["options"][0]["label"].str());
            } else {
                std::string a = trim(read_line(item["multiple"].boolean(false) ? "  numbers (comma separated) or text > " : "  number or text > "));
                if (a.empty() || a == "\x04") { dismissed = true; break; }
                for (const auto& tok : split(a, ',', false)) {
                    std::string t = trim(tok);
                    int n = atoi(t.c_str());
                    if (n >= 1 && n <= (int)item["options"].size() && std::to_string(n) == t) picked.push_back(item["options"][n - 1]["label"].str());
                    else picked.push_back(t);
                }
            }
            answers.push_back(picked);
        }
        if (dismissed) eng.reject_question(q.id);
        else eng.reply_question(q.id, answers);
    }
}

void wait_turn(Engine& eng, Printer& pr, const std::string& sid, bool yes) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    while (eng.busy(sid)) {
        if (g_interrupt.exchange(false)) {
            printf("\n%s(interrupted)%s\n", YELLOW, RESET);
            eng.abort(sid);
        }
        pr.drain();
        handle_requests(eng, pr, sid, yes);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    pr.drain();
    pr.end_reasoning();
    if (pr.line_open) { printf("\n"); pr.line_open = false; }
}

std::string pick_session(Engine& eng, const Options& o) {
    if (!o.session.empty()) return eng.has_session(o.session) ? o.session : "";
    if (o.cont) {
        auto list = eng.list_sessions();
        if (!list.empty()) return list.front().id;
    }
    return eng.create_session("", "", o.agent);
}

void print_models(Engine& eng, bool all) {
    size_t hidden = 0;
    for (const auto& p : eng.config().providers) {
        bool any_usable = false;
        for (const auto& m : p.models)
            if (p.usable(m) && eng.config().listed(m)) any_usable = true;
        if (!all && !any_usable) { hidden++; continue; }
        printf("%s%s%s (%s)%s\n", BOLD, p.name.c_str(), RESET, p.id.c_str(),
               !p.supported() ? "  — not on the console yet" : p.has_key() ? "" : p.keyless ? "  — free models only (no key)" : "  — no API key");
        for (const auto& m : p.models) {
            if (!eng.config().listed(m) || (!all && !p.usable(m))) continue;
            std::string d = m.name + (m.reasoning ? " · reasoning" : "") + (m.images ? " · vision" : "");
            printf("  %s/%s  %s%s%s%s\n", p.id.c_str(), m.id.c_str(), m.free ? "[Free] " : "", DIM, d.c_str(), RESET);
        }
    }
    if (hidden) printf("\n%zu more providers need a key (opencodenx models --all lists them).\n", hidden);
    printf("\nDefault: %s\n", eng.config().effective_model().c_str());
}

void chat(Engine& eng, Printer& pr, Options& o) {
    std::string sid = pick_session(eng, o);
    if (sid.empty()) { fprintf(stderr, "no such session\n"); return; }
    pr.session = sid;
    auto info = [&] {
        SessionInfo s;
        eng.session_copy(sid, s);
        return s;
    };
    printf("%sOpenCodeNX%s %s — session %s, agent %s, model %s\nType /help for commands, !cmd to run a shell command, Ctrl+D to quit.\n\n",
           BOLD, RESET, APP_VERSION, sid.c_str(), info().agent.c_str(), info().model.c_str());
    for (;;) {
        SessionInfo s = info();
        std::string prompt = std::string(CYAN) + "[" + s.agent + "] " + RESET + "> ";
        std::string line = read_line(prompt.c_str());
        if (line == "\x04") break;
        line = trim(line);
        if (line.empty()) continue;
        if (line[0] == '!') {
            std::string err;
            if (!eng.run_shell(sid, line.substr(1), &err)) printf("%s%s%s\n", RED, err.c_str(), RESET);
            else {
                SessionInfo s2 = info();
                const MessageInfo* m = s2.last_assistant();
                if (m && !m->parts.empty()) printf("%s\n", m->parts[0].state.output.c_str());
            }
            pr.drain();
            pr.tool_state.clear();
            continue;
        }
        if (line[0] == '/') {
            std::string cmd = line.substr(1), args;
            size_t sp = cmd.find(' ');
            if (sp != std::string::npos) { args = trim(cmd.substr(sp + 1)); cmd = cmd.substr(0, sp); }
            std::string err;
            if (cmd == "quit" || cmd == "exit" || cmd == "q") break;
            if (cmd == "help") {
                printf("/new  /sessions  /session <id>  /undo  /redo  /compact  /export  /models  /model <p/m>  /agents  /agent <name>\n"
                       "/effort [variant]  /rename <title>  /fork  /cd <dir>  /thinking show|hide  /yes  /quit\n");
                for (const auto& c : eng.commands()) printf("/%s  %s%s%s\n", c.name.c_str(), DIM, c.description.c_str(), RESET);
                continue;
            }
            if (cmd == "new") { sid = eng.create_session("", "", s.agent); pr.session = sid; printf("New session %s\n", sid.c_str()); continue; }
            if (cmd == "sessions") {
                for (const auto& x : eng.list_sessions())
                    printf("%s  %s  %s(%s, %zu messages)%s\n", x.id.c_str(), x.title.c_str(), DIM, relative_time(x.updated).c_str(), x.message_count, RESET);
                continue;
            }
            if (cmd == "session") { if (eng.has_session(args)) { sid = args; pr.session = sid; } else printf("no such session\n"); continue; }
            if (cmd == "undo") {
                std::string text;
                if (!eng.undo(sid, &err, &text)) printf("%s%s%s\n", RED, err.c_str(), RESET);
                else printf("Undid: %s%s\n", text.c_str(), err.empty() ? "" : (" (" + err + ")").c_str());
                continue;
            }
            if (cmd == "redo") { if (!eng.redo(sid, &err)) printf("%s%s%s\n", RED, err.c_str(), RESET); else printf("Redone.\n"); continue; }
            if (cmd == "compact") {
                printf("Compacting…\n");
                if (!eng.compact(sid, &err)) printf("%s%s%s\n", RED, err.c_str(), RESET);
                else printf("Done.\n");
                pr.drain();
                continue;
            }
            if (cmd == "export") {
                std::string path;
                if (eng.export_to_file(sid, path, &err)) printf("Exported to %s\n", path.c_str());
                else printf("%s%s%s\n", RED, err.c_str(), RESET);
                continue;
            }
            if (cmd == "models") { print_models(eng, args == "--all"); continue; }
            if (cmd == "model") { if (!eng.set_session_model(sid, args)) printf("unknown model\n"); else printf("Model: %s\n", args.c_str()); continue; }
            if (cmd == "agents") {
                for (const AgentInfo* a : eng.agents().primaries()) printf("%s  %s%s%s\n", a->name.c_str(), DIM, a->description.c_str(), RESET);
                continue;
            }
            if (cmd == "agent") { if (!eng.set_session_agent(sid, args)) printf("unknown agent\n"); continue; }
            if (cmd == "rename") { eng.rename_session(sid, args); continue; }
            if (cmd == "fork") { sid = eng.fork_session(sid); pr.session = sid; printf("Forked: %s\n", sid.c_str()); continue; }
            if (cmd == "cd") { if (!eng.set_session_cwd(sid, args)) printf("no such folder\n"); continue; }
            if (cmd == "thinking" && (args == "show" || args == "hide")) {
                g_show_thinking = args == "show";
                printf("Thinking %s\n", g_show_thinking ? "shown" : "hidden");
                continue;
            }
            if (cmd == "effort" || cmd == "variants" || cmd == "variant" || cmd == "thinking") {
                // As in OpenCode: /variants, also called /thinking and /effort.
                if (!args.empty()) {
                    if (!eng.set_session_variant(sid, args, &err)) printf("%s%s%s\n", RED, err.c_str(), RESET);
                    else printf("Variant: %s\n", args == "default" ? "default" : args.c_str());
                    continue;
                }
                Engine::VariantState vs = eng.session_variants(sid);
                if (vs.ids.empty()) {
                    printf("%s\n", vs.model.empty() ? "No model configured." : "No variants available: the current model does not support any variants.");
                    continue;
                }
                printf("%s%s%s\n", DIM, vs.model.c_str(), RESET);
                printf("%s default\n", vs.current.empty() ? "*" : " ");
                for (const auto& v : vs.ids) printf("%s %s\n", v == vs.current ? "*" : " ", v.c_str());
                printf("%s/effort <name> picks one%s\n", DIM, RESET);
                continue;
            }
            if (cmd == "yes") { o.yes = !o.yes; printf("Auto-approve %s\n", o.yes ? "on" : "off"); continue; }
            if (!eng.run_command(sid, cmd, args, &err)) { printf("%s%s%s\n", RED, err.c_str(), RESET); continue; }
            wait_turn(eng, pr, sid, o.yes);
            continue;
        }
        PromptInput in;
        in.session_id = sid;
        in.text = line;
        in.model = o.model;
        std::string err;
        if (!eng.prompt(in, &err)) { printf("%s%s%s\n", RED, err.c_str(), RESET); continue; }
        wait_turn(eng, pr, sid, o.yes);
        o.model.clear();
    }
}

std::atomic<bool> g_winch{false};

// `opencodenx term`: this terminal in raw mode, its keys going to an nxsh
// Tty as the WebUI's terminal panel sends them.
int term(const Options& o) {
    struct termios old;
    bool tty = isatty(0) && tcgetattr(0, &old) == 0;
    if (tty) {
        struct termios raw = old;
        cfmakeraw(&raw);
        tcsetattr(0, TCSANOW, &raw);
    }
    auto size = [](int& r, int& c) {
        struct winsize ws;
        if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col) {
            r = ws.ws_row;
            c = ws.ws_col;
        }
    };
    int rows = 24, cols = 80;
    size(rows, cols);
    signal(SIGWINCH, [](int) { g_winch = true; });
    nxsh::Tty t(
        [](const std::string& s) {
            fwrite(s.data(), 1, s.size(), stdout);
            fflush(stdout);
        },
        rows, cols);
    std::atomic<bool> done{false};
    int code = 0;
    nxsh::Options so;
    so.cwd = "/";
    so.env["HOME"] = o.data;
    platform::spawn_thread(
        [&] {
            code = nxsh::interactive(t, so);
            done = true;
        },
        1024 * 1024);
    bool eof = false;
    while (!done) {
        if (g_winch.exchange(false)) {
            size(rows, cols);
            t.resize(rows, cols);
        }
        if (eof) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        struct pollfd p{0, POLLIN, 0};
        if (poll(&p, 1, 100) <= 0) continue;
        char b[4096];
        ssize_t n = read(0, b, sizeof b);
        if (n > 0) {
            t.input(std::string(b, (size_t)n));
        } else if (tty) {
            t.hangup();
            eof = true;
        } else {
            t.input("\x04");   // a pipe ended: ^D once the shell has read the rest
            eof = true;
        }
    }
    if (tty) tcsetattr(0, TCSANOW, &old);
    return code;
}

}  // namespace

int main(int argc, char** argv) {
    Options o;
    std::string cmd;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "--root") o.root = next();
        else if (a == "--data") o.data = next();
        else if (a == "-m" || a == "--model") o.model = next();
        else if (a == "--agent") o.agent = next();
        else if (a == "--variant") o.variant = next();
        else if (a == "-s" || a == "--session") o.session = next();
        else if (a == "-c" || a == "--continue") o.cont = true;
        else if (a == "-y" || a == "--yes") o.yes = true;
        else if (a == "--thinking") g_show_thinking = true;
        else if (a == "--json") o.json = true;
        else if (a == "--port") o.port = atoi(next().c_str());
        else if (a == "--password") o.password = next();
        else if (a == "--no-pairing") o.no_pairing = true;
        else if (a == "--places") o.places = next();
        else if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (a == "-v" || a == "--version") { printf("%s\n", APP_VERSION); return 0; }
        else if (cmd.empty()) cmd = a;
        else o.args.push_back(a);
    }
    if (cmd.empty()) cmd = "chat";

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, [](int) {
        if (g_interrupt.exchange(true)) _exit(130);
    });

    // The PC's side of a paired PC needs no SD card folder.
    if (cmd == "screenshot") return screenshot::main_command(o.args);
    if (cmd == "show") return screenshot::show_command(o.args);

    if (cmd == "runner") {
        http::global_init();
        http::set_user_agent(std::string("OpenCodeNX/") + APP_VERSION);
        if (const char* ca = getenv("SSL_CERT_FILE")) http::set_ca_file(ca);
        return runner::client_main(o.args, &g_interrupt);
    }

    std::string root = o.root;
    if (root.empty()) root = ".";
    if (system(("mkdir -p '" + root + "'").c_str()) != 0) {}
    char real_root[4096];
    if (!realpath(root.c_str(), real_root)) { fprintf(stderr, "bad --root %s\n", root.c_str()); return 1; }
    vfs::set_root(real_root);
    vfs::set_home(o.data);
    platform::init();
    if (!o.places.empty()) {
        // Preview the console's /@ places with a folder (nand/, saves/, system-saves/, romfs/).
        char real_places[4096];
        if (!realpath(o.places.c_str(), real_places)) { fprintf(stderr, "bad --places %s\n", o.places.c_str()); return 1; }
        vfs::set_provider(vfs::FolderPlaces::preview(real_places));
    }
    http::global_init();
    http::set_user_agent(std::string("OpenCodeNX/") + APP_VERSION);
    if (const char* ca = getenv("SSL_CERT_FILE")) http::set_ca_file(ca);

    if (cmd == "console-sim") {
        // ocnxd's own server over a pretend console, with its settings written
        // where this root's OpenCodeNX looks for them.
        ocnxd::FakeBackend be;
        std::string data = "/switch/OpenCodeNX";
        vfs::mkdirs(data);
        ocnxd::Server srv(be, vfs::real(data), vfs::real("/"));
        ocnxd::Config cfg;
        std::string text;
        Json c = Json::object();
        if (vfs::read_file(data + "/console-control.json", text)) Json::parse(text, c);
        if (c["token"].str().size() < 16) c["token"] = platform::random_hex(16);
        cfg.token = c["token"].str();
        cfg.port = o.port > 0 ? o.port : ocnxd::kDefaultPort;
        c["port"] = cfg.port;
        c["enabled"] = true;
        vfs::write_file(data + "/console-control.json", c.dump(2) + "\n");
        // "web": {"on": true, "port": N} there: the console's own page on N
        // too, as while the app is closed.
        ocnxd::Config file;
        if (ocnxd::config_load(vfs::real(data + "/console-control.json"), file)) {
            cfg.web_port = file.web_port;
            cfg.web_open = file.web_open;
        }
        // OCNX_FAKE_H264=FILE.h264: the game's video (the live picture's video=h264).
        if (const char* h = getenv("OCNX_FAKE_H264")) {
            std::string v;
            if (FILE* f = fopen(h, "rb")) {
                char tmp[65536];
                for (size_t n; (n = fread(tmp, 1, sizeof tmp, f)) > 0;) v.append(tmp, n);
                fclose(f);
            }
            if (!v.empty()) be.set_video(ocnxd::FakeBackend::split_access_units(v));
            else fprintf(stderr, "console-sim: can't read %s\n", h);
        }
        // OCNX_FAKE_FRAMETAP=HOST:PORT: Switch Frame Tap "runs", its stream there.
        if (const char* t = getenv("OCNX_FAKE_FRAMETAP")) {
            cfg.frame_tap = t;
            be.is_running = [](uint64_t id) { return id == ocnxd::kFrameTapProgram; };
        }
        std::string err;
        if (!srv.listen(cfg, err)) { fprintf(stderr, "console-sim: %s\n", err.c_str()); return 1; }
        printf("A pretend console (OpenCodeNX sysmodule %s) at http://127.0.0.1:%d\ntoken %s\n", ocnxd::kVersion, srv.port(), cfg.token.c_str());
        fflush(stdout);
        std::thread game([&] {
            while (!g_interrupt) {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                be.game_tick();
            }
            srv.stop();
        });
        srv.serve();
        game.join();
        return 0;
    }

    if (cmd == "sh") {
        nxsh::Options so;
        so.cwd = "/";
        so.env["HOME"] = o.data;
        so.on_output = nullptr;
        so.terminal = isatty(1);
        so.timeout_ms = 0;   // a command on the PC runs until it ends (or ^C)
        nxsh::Result r = nxsh::run(join(o.args, " "), so);
        fwrite(r.output.data(), 1, r.output.size(), stdout);
        return r.exit_code;
    }

    if (cmd == "term") return term(o);

    Engine eng;
    std::string err;
    eng.init(o.data, "/", &err);
    if (!err.empty()) fprintf(stderr, "%sConfig warnings:%s\n%s\n", YELLOW, RESET, err.c_str());
    if (o.yes) eng.config().auto_approve = true;

    if (cmd == "mcp") {
        // mcp [list]: the config's MCP servers, how they are, and their tools.
        eng.mcp().wait_ready(60000);
        auto all = eng.mcp().status();
        if (all.empty()) printf("No MCP servers are set up (\"mcp\" in opencodenx.json).\n");
        auto tools = eng.mcp().tools();
        int rc = 0;
        for (const auto& st : all) {
            printf("%s  %s  %s (%s)\n", st.status == "connected" ? "●" : "○", st.name.c_str(), st.status.c_str(), st.target.c_str());
            if (!st.error.empty()) {
                printf("    %s\n", replace_all(st.error, "\n", "\n    ").c_str());
                rc = 1;
            }
            for (const auto& t : tools)
                if (t.server == st.name) printf("    %s  %s\n", t.id.c_str(), t.description.substr(0, 80).c_str());
        }
        return rc;
    }

    if (cmd == "tool") {
        // tool NAME JSON...: runs a tool directly, once per JSON argument, in
        // one session (a browser keeps its pages between the calls).
        if (o.args.empty()) { fprintf(stderr, "usage: opencodenx tool NAME JSON...\n"); return 2; }
        Tool* t = eng.tools().get(o.args[0]);
        std::unique_ptr<Tool> from_mcp;
        mcp::ToolDef def;
        if (!t) {   // an MCP server's tool, once the servers have started
            eng.mcp().wait_ready(60000);
            if (eng.mcp().find(o.args[0], def)) t = (from_mcp = make_mcp_tool(eng.mcp(), def)).get();
        }
        if (!t) { fprintf(stderr, "no tool named %s\n", o.args[0].c_str()); return 2; }
        ToolContext tc;
        tc.engine = &eng;
        tc.session_id = eng.create_session();
        tc.agent = "build";
        tc.cancel = &g_interrupt;
        tc.ask = [&](const PermissionNeed& n, std::string*) {
            fprintf(stderr, "[asked: %s %s]%s\n", n.action.c_str(), join(n.resources, " ").c_str(), o.yes ? "" : " (refused; --yes allows)");
            return o.yes;
        };
        int rc = 0;
        for (size_t i = 1; i < o.args.size(); i++) {
            Json in;
            std::string perr;
            if (!Json::parse(o.args[i], in, &perr)) { fprintf(stderr, "bad JSON: %s\n", perr.c_str()); return 2; }
            tc.call_id = "call_" + std::to_string(i);
            ToolResult r = t->execute(in, tc);
            // OCNX_TOOL_IMAGES=DIR keeps the pictures a tool returns (a
            // homebrew app's screen, a page's screenshot) as DIR/<call>-<n>.png.
            const char* keep = getenv("OCNX_TOOL_IMAGES");
            for (size_t k = 0; keep && *keep && k < r.images.size(); k++) {
                std::string ext = r.images[k].mime == "image/jpeg" ? ".jpg" : r.images[k].mime == "image/webp" ? ".webp" : ".png";
                std::string file = std::string(keep) + "/" + tc.call_id + "-" + std::to_string(k + 1) + ext;
                std::string bytes = base64_decode(r.images[k].base64);
                FILE* f = fopen(file.c_str(), "wb");
                if (f) {
                    fwrite(bytes.data(), 1, bytes.size(), f);
                    fclose(f);
                    fprintf(stderr, "[image: %s]\n", file.c_str());
                }
            }
            printf("%s%s\n", o.args.size() > 2 ? ("── " + t->title(in) + (r.error ? " (error)" : "") + "\n").c_str() : "", r.output.c_str());
            if (r.error) rc = 1;
        }
        return rc;
    }

    Printer pr;
    pr.json = o.json;
    eng.subscribe([&](const Event& e) { pr.push(e); });

    if (cmd == "models" && !o.args.empty() && (o.args[0] == "refresh" || o.args[0] == "build")) {
        catalog::Data d;
        if (eng.config().catalog) d = *eng.config().catalog;
        std::string e;
        bool ok = catalog::refresh(d, nullptr, &e);
        if (!e.empty()) fprintf(stderr, "%s%s%s\n", YELLOW, e.c_str(), RESET);
        if (!ok) return 1;
        size_t free = 0;
        for (const auto& p : d.providers)
            for (const auto& m : p.models)
                if (m.free && !m.deprecated()) free++;
        printf("%zu providers, %zu models (%zu free). Saved to %s\n", d.providers.size(), d.model_count(), free,
               catalog::cache_path().c_str());
        if (o.args[0] == "build") {
            if (o.args.size() < 2) { fprintf(stderr, "models build FILE\n"); return 2; }
            std::string gz;
            zip::gzip(catalog::encode(d), gz);
            FILE* f = fopen(o.args[1].c_str(), "wb");
            if (!f || fwrite(gz.data(), 1, gz.size(), f) != gz.size()) { fprintf(stderr, "cannot write %s\n", o.args[1].c_str()); return 1; }
            fclose(f);
            printf("Wrote %s (%zu bytes)\n", o.args[1].c_str(), gz.size());
        }
        return 0;
    }
    if (cmd == "models") { print_models(eng, !o.args.empty() && o.args[0] == "--all"); return 0; }
    if (cmd == "sessions") {
        for (const auto& s : eng.list_sessions())
            printf("%s  %s  (%s, %zu messages)\n", s.id.c_str(), s.title.c_str(), relative_time(s.updated).c_str(), s.message_count);
        return 0;
    }
    if (cmd == "export") {
        if (o.args.empty()) { fprintf(stderr, "export <session>\n"); return 1; }
        printf("%s", eng.export_markdown(o.args[0]).c_str());
        return 0;
    }
    if (cmd == "auth") {
        if (o.args.size() == 3 && o.args[0] == "set") {
            if (!eng.config().set_api_key(o.args[1], o.args[2], &err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
            printf("Saved the key for %s.\n", o.args[1].c_str());
            return 0;
        }
        if (o.args.size() == 2 && (o.args[0] == "rm" || o.args[0] == "remove")) return eng.config().remove_api_key(o.args[1]) ? 0 : 1;
        fprintf(stderr, "auth set <provider> <key> | auth rm <provider>\n");
        return 1;
    }
    if (cmd == "serve") {
        Server srv(eng);
        if (o.no_pairing) eng.config().server_pairing = false;
        if (!srv.start(o.port, o.password.empty() ? eng.config().server_password : o.password, &err)) {
            fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        printf("OpenCodeNX server on http://127.0.0.1:%d/ (and %s)\n", o.port, srv.url().c_str());
        if (srv.auth_required()) printf("Sign in a browser with %s (or the code %s)\n", srv.pair_url().c_str(), srv.pairing_code().c_str());
        fflush(stdout);
        if (eng.config().models_refresh) eng.start_catalog_refresh();
        while (!g_interrupt.load()) {
            pr.drain();   // keep the queue small
            eng.apply_catalog();
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        srv.stop();
        return 0;
    }
    if (cmd == "run") {
        std::string text = join(o.args, " ");
        if (text.empty() && !isatty(0)) {
            std::string line;
            while (std::getline(std::cin, line)) text += line + "\n";
        }
        if (trim(text).empty()) { fprintf(stderr, "run <message>\n"); return 1; }
        std::string sid = pick_session(eng, o);
        if (sid.empty()) { fprintf(stderr, "no such session\n"); return 1; }
        pr.session = sid;
        PromptInput in;
        in.session_id = sid;
        in.text = text;
        in.model = o.model;
        in.agent = o.agent;
        in.variant = o.variant;
        if (!eng.prompt(in, &err)) { fprintf(stderr, "%s\n", err.c_str()); return 1; }
        wait_turn(eng, pr, sid, o.yes);
        SessionInfo s;
        eng.session_copy(sid, s);
        const MessageInfo* last = s.last_assistant();
        if (!o.json) fprintf(stderr, "%s[session %s · %lld in / %lld out tokens · $%.4f]%s\n", DIM, sid.c_str(), (long long)s.tokens.input,
                             (long long)s.tokens.output, s.cost, RESET);
        // Let the background title finish so it is saved.
        for (int i = 0; i < 50 && !s.title_generated; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        return last && !last->error.empty() && last->error != "Aborted" ? 1 : 0;
    }
    if (cmd == "chat") {
        chat(eng, pr, o);
        return 0;
    }
    usage();
    return 1;
}
