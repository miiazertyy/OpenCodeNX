// bench.cpp — see bench.hpp.
#ifndef __SWITCH__
#include "bench.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

#include "app.hpp"
#include "core/engine.hpp"
#include "core/session.hpp"
#include "core/util.hpp"
#include "core/vfs.hpp"
#include "gfx.hpp"

namespace oc::ui::bench {

namespace {

std::atomic<bool> running{false};
constexpr int kWebPort = 4197;
int listen_fd = -1;
std::thread server_thread;

// About 1500 words of the Markdown an agent writes: headings, lists, code.
std::string long_answer() {
    std::string s;
    for (int i = 1; i <= 12; i++) {
        s += "## Step " + std::to_string(i) + ": checking the configuration\n\n";
        s += "The file `/atmosphere/config/system_settings.ini` controls how the console behaves after boot. "
             "I read it, compared it with the defaults and found two values that differ. Here is what each "
             "one does and why the change is safe.\n\n";
        s += "* **usb30_force_enabled** turns on USB 3.0, which is faster but can disturb wireless controllers\n";
        s += "* **dmnt_cheats_enabled_by_default** decides whether cheats load with every game\n";
        s += "* **enable_dns_mitm** answers lookups for Nintendo's servers locally\n\n";
        s += "```ini\n[usb]\nusb30_force_enabled = u8!0x1\n\n[atmosphere]\ndmnt_cheats_enabled_by_default = u8!0x0\n"
             "enable_dns_mitm = u8!0x1\nadd_defaults_to_dns_hosts = u8!0x1\n```\n\n";
        s += "After the change, restart the console so Atmosphère reads the file again. Nothing else needs to "
             "be touched, and the previous version is saved, so `/undo` puts it back.\n\n";
    }
    return s;
}

std::vector<std::string> chunks(const std::string& text) {
    // About one word per chunk, like a model's tokens.
    std::vector<std::string> out;
    std::string cur;
    for (char c : text) {
        cur += c;
        if (c == ' ' || c == '\n') {
            out.push_back(cur);
            cur.clear();
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

bool send_all(int fd, const std::string& s) {
    size_t off = 0;
    while (off < s.size()) {
        ssize_t n = ::send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
        if (n <= 0) return false;
        off += (size_t)n;
    }
    return true;
}

std::string chunk_event(const std::string& content, bool last) {
    Json j = Json::object();
    j["id"] = "bench";
    j["object"] = "chat.completion.chunk";
    Json ch = Json::object();
    ch["index"] = 0;
    Json d = Json::object();
    if (!content.empty()) d["content"] = content;
    ch["delta"] = d;
    if (last) ch["finish_reason"] = "stop";
    Json arr = Json::array();
    arr.push_back(ch);
    j["choices"] = arr;
    if (last) {
        Json u = Json::object();
        u["prompt_tokens"] = 1200;
        u["completion_tokens"] = 2000;
        u["total_tokens"] = 3200;
        j["usage"] = u;
    }
    return "data: " + j.dump() + "\n\n";
}

// One OpenAI-style streaming answer per connection: the long answer for the
// agent (its request has tools), a short title otherwise.
void serve(int fd) {
    std::string req;
    char buf[8192];
    size_t want = std::string::npos;
    while (true) {
        ssize_t n = ::recv(fd, buf, sizeof buf, 0);
        if (n <= 0) break;
        req.append(buf, (size_t)n);
        size_t he = req.find("\r\n\r\n");
        if (he != std::string::npos && want == std::string::npos) {
            size_t cl = to_lower(req.substr(0, he)).find("content-length:");
            want = he + 4 + (cl == std::string::npos ? 0 : (size_t)atol(req.c_str() + cl + 15));
        }
        if (want != std::string::npos && req.size() >= want) break;
    }
    bool agent = req.find("\"tools\"") != std::string::npos;
    send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n");
    if (agent) {
        for (const auto& c : chunks(long_answer())) {
            if (!running || !send_all(fd, chunk_event(c, false))) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
    } else {
        send_all(fd, chunk_event("Benchmark", false));
    }
    send_all(fd, chunk_event("", true));
    send_all(fd, "data: [DONE]\n\n");
    ::close(fd);
}

int start_server() {
    listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) return 0;
    int one = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (::bind(listen_fd, (sockaddr*)&a, sizeof a) != 0 || ::listen(listen_fd, 8) != 0) return 0;
    socklen_t len = sizeof a;
    getsockname(listen_fd, (sockaddr*)&a, &len);
    running = true;
    server_thread = std::thread([] {
        while (running) {
            int c = ::accept(listen_fd, nullptr, nullptr);
            if (c < 0) break;
            std::thread(serve, c).detach();
        }
    });
    return ntohs(a.sin_port);
}

Part text_part(const std::string& type, const std::string& text) {
    Part p;
    p.id = new_id("prt");
    p.type = type;
    p.text = text;
    return p;
}

Part tool_part(const std::string& tool, const Json& input, const std::string& title, const Json& md, const std::string& output) {
    Part p;
    p.id = new_id("prt");
    p.type = "tool";
    p.tool = tool;
    p.call_id = new_id("call");
    p.state.status = "completed";
    p.state.input = input;
    p.state.title = title;
    p.state.metadata = md;
    p.state.output = output;
    return p;
}

SessionInfo make_session(const std::string& title, int turns, int64_t when) {
    SessionInfo s;
    s.id = new_id("ses");
    s.title = title;
    s.model = "bench/stream";
    s.created = s.updated = when;
    std::string file_lines;
    for (int i = 1; i <= 40; i++) file_lines += std::to_string(i) + "\tkey_" + std::to_string(i) + " = u8!0x" + std::to_string(i % 2) + "\n";
    std::string diff = "--- a/atmosphere/config/system_settings.ini\n+++ b/atmosphere/config/system_settings.ini\n@@ -1,8 +1,8 @@\n"
                       " [usb]\n-usb30_force_enabled = u8!0x0\n+usb30_force_enabled = u8!0x1\n \n [atmosphere]\n"
                       "-dmnt_cheats_enabled_by_default = u8!0x1\n+dmnt_cheats_enabled_by_default = u8!0x0\n enable_dns_mitm = u8!0x1\n";
    std::string answer = long_answer().substr(0, 1800);
    for (int t = 0; t < turns; t++) {
        MessageInfo u;
        u.id = new_id("msg");
        u.role = "user";
        u.created = when + t * 60000;
        u.parts.push_back(text_part("text", "Turn " + std::to_string(t + 1) + ": check my Atmosphère settings and fix anything odd."));
        s.messages.push_back(u);
        MessageInfo a;
        a.id = new_id("msg");
        a.role = "assistant";
        a.agent = "build";
        a.model = "bench/stream";
        a.created = u.created + 1000;
        a.completed = u.created + 9000;
        a.parts.push_back(text_part("reasoning", "The user wants the settings checked. I will read the file first, "
                                                 "then compare it with the defaults and edit what differs."));
        Json rin = Json::object();
        rin["filePath"] = "/atmosphere/config/system_settings.ini";
        Json rmd = Json::object();
        a.parts.push_back(tool_part("read", rin, "/atmosphere/config/system_settings.ini", rmd, file_lines));
        Json emd = Json::object();
        emd["added"] = 2;
        emd["removed"] = 2;
        emd["diff"] = diff;
        a.parts.push_back(tool_part("edit", rin, "/atmosphere/config/system_settings.ini", emd, "Edited the file."));
        Json bin = Json::object();
        bin["command"] = "ls -l /switch";
        Json bmd = Json::object();
        bmd["output"] = file_lines.substr(0, 600);
        bmd["exit"] = 0;
        a.parts.push_back(tool_part("bash", bin, "ls -l /switch", bmd, ""));
        a.parts.push_back(text_part("text", answer));
        a.cost = 0.0021;
        a.finish = "stop";
        s.messages.push_back(a);
        s.cost += a.cost;
    }
    return s;
}

void print_ms(const char* what, double us) { printf("  %-44s %9.2f ms\n", what, us / 1000.0); }

long rss_kb() {
    FILE* f = fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[256];
    long kb = 0;
    while (fgets(line, sizeof line, f))
        if (strncmp(line, "VmRSS:", 6) == 0) kb = atol(line + 6);
    fclose(f);
    return kb;
}

struct FrameStats {
    int frames = 0;
    int64_t update_us = 0, render_us = 0, worst_us = 0, worst_update_us = 0;
    long calls = 0;
    void add(int64_t u, int64_t r, int c) {
        frames++;
        update_us += u;
        worst_update_us = std::max(worst_update_us, u);
        render_us += r;
        worst_us = std::max(worst_us, u + r);
        calls += c;
    }
    void print(const char* name) const {
        if (!frames) return;
        printf("  %s: %d frames\n", name, frames);
        print_ms("    update (layout), average", (double)update_us / frames);
        print_ms("    update (layout), worst", (double)worst_update_us);
        print_ms("    render, average", (double)render_us / frames);
        print_ms("    worst frame", (double)worst_us);
        printf("  %-44s %9ld\n", "    draw calls per frame", calls / frames);
    }
};

void frame(App& app, Gfx& gfx, FrameStats& fs) {
    int64_t t0 = now_us();
    app.update();
    int64_t t1 = now_us();
    gfx.reset_stats();
    app.render();
    int64_t t2 = now_us();
    fs.add(t1 - t0, t2 - t1, gfx.draw_calls());
}

// A browser's event stream: counts what it receives while the answer streams.
struct StreamClient {
    std::atomic<bool> stop{false};
    std::atomic<int> reads{0}, events{0}, deltas{0};
    std::atomic<long> bytes{0};
    std::thread t;
    void start() {
        t = std::thread([this] {
            int fd = ::socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            a.sin_port = htons(kWebPort);
            if (fd < 0 || ::connect(fd, (sockaddr*)&a, sizeof a) != 0) {
                if (fd >= 0) ::close(fd);
                return;
            }
            timeval tv{0, 200000};
            setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            send_all(fd, "GET /event HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
            std::string carry;
            char buf[16384];
            while (!stop) {
                ssize_t n = ::recv(fd, buf, sizeof buf, 0);
                if (n == 0) break;
                if (n < 0) continue;
                reads++;
                bytes += n;
                carry.append(buf, (size_t)n);
                size_t p;
                while ((p = carry.find("\n\n")) != std::string::npos) {
                    std::string ev = carry.substr(0, p);
                    carry.erase(0, p + 2);
                    if (ev.rfind("data: ", 0) != 0) continue;
                    events++;
                    if (ev.find("message.part.delta") != std::string::npos) deltas++;
                }
            }
            ::close(fd);
        });
    }
    void finish() {
        stop = true;
        if (t.joinable()) t.join();
    }
};

}  // namespace

bool prepare(const std::string& data_dir, std::string* long_id, std::string* err) {
    int port = start_server();
    if (!port) {
        if (err) *err = "cannot start the fake model server";
        return false;
    }
    std::string cfg = "{\n  \"model\": \"bench/stream\",\n  \"small_model\": \"bench/stream\",\n"
                      "  \"server\": {\"enabled\": true, \"port\": " + std::to_string(kWebPort) + "},\n  \"autoupdate\": false,\n"
                      "  \"provider\": {\"bench\": {\"name\": \"Bench\", \"needs_key\": false,\n"
                      "    \"options\": {\"baseURL\": \"http://127.0.0.1:" + std::to_string(port) + "/v1\"},\n"
                      "    \"models\": {\"stream\": {\"name\": \"Stream\", \"tool_call\": true}}}}\n}\n";
    vfs::remove_tree(data_dir);
    vfs::mkdirs(data_dir + "/sessions");
    if (!vfs::write_file(data_dir + "/opencodenx.json", cfg, false, err)) return false;
    // The Web UI without signing in, for the event stream client below.
    if (!vfs::write_file(data_dir + "/state.json", "{\"server_pairing\": false}\n", false, err)) return false;
    SessionStore store;
    store.set_dir(data_dir + "/sessions");
    int64_t base = now_ms() - 600LL * 86400000;
    for (int i = 0; i < 500; i++) {
        SessionInfo s = make_session("Saved session " + std::to_string(i + 1), 2, base + (int64_t)i * 3600000);
        if (!store.save(s, err)) return false;
    }
    SessionInfo big = make_session("A long chat (150 turns)", 150, now_ms() - 3600000);
    big.log_gen = 1;   // as the engine writes it
    if (!store.save(big, err)) return false;
    *long_id = big.id;
    return true;
}

int run(Engine& eng, App& app, Gfx& gfx, const std::string& long_id) {
    printf("OpenCodeNX benchmark (desktop, software renderer, 1280x720)\n\n");

    printf("Sessions (500 saved + one with 150 turns)\n");
    int64_t t0 = now_us();
    auto list = eng.list_sessions();
    print_ms("list, first time", (double)(now_us() - t0));
    t0 = now_us();
    list = eng.list_sessions();
    print_ms("list, again", (double)(now_us() - t0));
    eng.flush_saves();
    {
        SessionStore fresh;   // as after a restart: what is on the SD card
        fresh.set_dir(eng.data_dir() + "/sessions");
        t0 = now_us();
        auto l2 = fresh.list();
        print_ms("list after a restart", (double)(now_us() - t0));
    }
    std::string file;
    vfs::read_file(eng.data_dir() + "/sessions/" + long_id + ".json", file, 256u << 20);
    printf("  %-44s %9.1f KB\n", "long chat file", file.size() / 1024.0);

    t0 = now_us();
    SessionInfo copy;
    eng.session_copy(long_id, copy);
    print_ms("load the long chat", (double)(now_us() - t0));
    t0 = now_us();
    std::string text = copy.to_json(true).dump(1);
    print_ms("serialize it, indented (saved before)", (double)(now_us() - t0));
    t0 = now_us();
    std::string compact = copy.to_json(true).dump();
    print_ms("serialize it, compact (saved now)", (double)(now_us() - t0));
    printf("  %-44s %9.1f KB\n", "compact size", compact.size() / 1024.0);
    SessionStore tmp;
    tmp.set_dir("/bench-save");
    vfs::mkdirs("/bench-save");
    t0 = now_us();
    tmp.save(copy);
    print_ms("save it", (double)(now_us() - t0));
    vfs::remove_tree("/bench-save");

    {
        // After a restart: nothing in memory but the index.
        Engine cold;
        cold.init(eng.data_dir(), "/");
        App capp(cold, nullptr, gfx, 1280, 720);
        FrameStats fs;
        t0 = now_us();
        capp.open("sessions");
        print_ms("Y (the session list) after a restart", (double)(now_us() - t0));
        frame(capp, gfx, fs);
        for (int i = 0; i < 200 && capp.sessions_reading(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        t0 = now_us();
        frame(capp, gfx, fs);
        print_ms("  its frame when the folder is read", (double)(now_us() - t0));
    }

    {
        // Picked in the list after a restart: read while the app draws on.
        Engine cold;
        cold.init(eng.data_dir(), "/");
        App capp(cold, nullptr, gfx, 1280, 720);
        FrameStats fs;
        frame(capp, gfx, fs);
        t0 = now_us();
        capp.show_session(long_id);
        print_ms("pick the long chat after a restart", (double)(now_us() - t0));
        FrameStats meanwhile;
        for (int i = 0; i < 500 && capp.session() != long_id; i++) frame(capp, gfx, meanwhile);
        print_ms("  until it shows", (double)(now_us() - t0));
        while (capp.sessions_reading()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    printf("\nOpening the long chat\n");
    FrameStats open;
    t0 = now_us();
    app.open_session(long_id);
    frame(app, gfx, open);
    print_ms("open + first frame", (double)(now_us() - t0));

    printf("\nScrolling through it (240 frames)\n");
    FrameStats scroll;
    for (int i = 0; i < 240; i++) {
        app.scroll_by(i < 120 ? -400.0f : 400.0f);
        frame(app, gfx, scroll);
    }
    scroll.print("scroll");

    // The menus: the + menu and the model list (hundreds of rows), scrolled
    // as the stick does, a few pixels each frame.
    for (const char* what : {"settings", "models"}) {
        app.open(what);
        frame(app, gfx, open);
        printf("\nScrolling the %s list (240 frames)\n", what);
        FrameStats ms;
        for (int i = 0; i < 240; i++) {
            app.scroll_by(i < 120 ? 24.0f : -24.0f);
            frame(app, gfx, ms);
        }
        ms.print("scroll");
        app.press(Btn::B);
        frame(app, gfx, open);
    }

    printf("\nStreaming a 1500-word answer (about 330 words a second)\n");
    std::atomic<int> deltas{0}, events{0};
    int sub = eng.subscribe([&](const Event& e) {
        events++;
        if (e.type == "message.part.delta") deltas++;
    });
    StreamClient web;
    web.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    uint64_t written0 = SessionStore::bytes_written();
    app.open("new");
    app.paste("Check my Atmosphère settings and explain each step.");
    app.key_enter(false);
    FrameStats stream;
    int64_t start = now_us();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    while (eng.busy(app.session()) && now_us() - start < 60'000'000) {
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        frame(app, gfx, stream);
    }
    int64_t total = now_us() - start;
    eng.unsubscribe(sub);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    web.finish();
    stream.print("stream");
    print_ms("  whole answer", (double)total);
    printf("  %-44s %9d\n", "  delta events", deltas.load());
    printf("  %-44s %9d\n", "  all events", events.load());
    printf("  Web UI event stream (one browser)\n");
    printf("  %-44s %9d\n", "    events received", web.events.load());
    printf("  %-44s %9d\n", "    of them streaming pieces", web.deltas.load());
    printf("  %-44s %9d\n", "    network reads", web.reads.load());
    printf("  %-44s %9.1f KB\n", "    bytes", web.bytes.load() / 1024.0);
    printf("  %-44s %9.1f KB\n", "  written to the SD card (sessions)", (SessionStore::bytes_written() - written0) / 1024.0);

    printf("\nThe same answer at the end of the long chat\n");
    {
        eng.flush_saves();
        uint64_t w0 = SessionStore::bytes_written();
        app.open_session(long_id);
        FrameStats fs;
        frame(app, gfx, fs);
        app.paste("And once more, step by step.");
        app.key_enter(false);
        int64_t t1 = now_us();
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        while (eng.busy(long_id) && now_us() - t1 < 60'000'000) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            frame(app, gfx, fs);
        }
        eng.flush_saves();
        fs.print("stream");
        printf("  %-44s %9.1f KB\n", "  written to the SD card (sessions)", (SessionStore::bytes_written() - w0) / 1024.0);
        // What a restart would read back.
        SessionStore fresh;
        fresh.set_dir(eng.data_dir() + "/sessions");
        SessionInfo disk, mem;
        fresh.load(long_id, disk);
        eng.session_copy(long_id, mem);
        bool same = disk.to_json(true, false).dump() == mem.to_json(true, false).dump();
        printf("  %-44s %9s\n", "  saved copy matches", same ? "yes" : "NO");
    }

    printf("\nIdle (2 seconds, nothing changes)\n");
    {
        int rendered = 0, loops = 0;
        int64_t end = now_us() + 2'000'000;
        while (now_us() < end) {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
            app.update();
            loops++;
            if (app.frame_due()) {
                app.render();
                rendered++;
            }
        }
        printf("  %-44s %6d of %d\n", "frames drawn", rendered, loops);
    }

    printf("\nMemory\n  %-44s %9.1f MB\n", "resident", rss_kb() / 1024.0);
    return 0;
}

void stop() {
    running = false;
    if (listen_fd >= 0) {
        ::shutdown(listen_fd, SHUT_RDWR);
        ::close(listen_fd);
        listen_fd = -1;
    }
    if (server_thread.joinable()) server_thread.join();
}

}  // namespace oc::ui::bench
#endif
