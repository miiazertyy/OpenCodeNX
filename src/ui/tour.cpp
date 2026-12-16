// tour.cpp — see tour.hpp.
#ifndef __SWITCH__
#include "tour.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <functional>
#include <thread>
#include <vector>

#include "app.hpp"
#include "core/engine.hpp"
#include "core/image.hpp"
#include "core/util.hpp"
#include "core/vfs.hpp"

namespace oc::ui::tour {

namespace {

std::atomic<bool> running{false};
int listen_fd = -1;
std::thread server_thread;

const char* kSettingsPath = "/atmosphere/config/system_settings.ini";

const char* kSettings =
    "; Atmosphère's system settings: lines that start with ; keep the default.\n"
    "\n"
    "[eupld]\n"
    "; upload_enabled = u8!0x0\n"
    "\n"
    "[usb]\n"
    "; Enable USB 3.0 superspeed for homebrew\n"
    "; usb30_force_enabled = u8!0x0\n"
    "\n"
    "[atmosphere]\n"
    "; enable_dns_mitm = u8!0x1\n"
    "; add_defaults_to_dns_hosts = u8!0x1\n";

bool send_all(int fd, const std::string& s) {
    size_t off = 0;
    while (off < s.size()) {
        ssize_t n = ::send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
        if (n <= 0) return false;
        off += (size_t)n;
    }
    return true;
}

std::string event(const Json& delta, const std::string& finish) {
    Json j = Json::object();
    j["id"] = "tour";
    j["object"] = "chat.completion.chunk";
    Json ch = Json::object();
    ch["index"] = 0;
    ch["delta"] = delta;
    if (!finish.empty()) ch["finish_reason"] = finish;
    Json arr = Json::array();
    arr.push_back(ch);
    j["choices"] = arr;
    if (!finish.empty()) {
        Json u = Json::object();
        u["prompt_tokens"] = 9400;
        u["completion_tokens"] = 180;
        u["total_tokens"] = 9580;
        j["usage"] = u;
    }
    return "data: " + j.dump() + "\n\n";
}

// Streams text about a word at a time, as a model's tokens come.
bool stream_text(int fd, const std::string& text, int ms) {
    std::string cur;
    for (char c : text) {
        cur += c;
        if (c == ' ' || c == '\n') {
            Json d = Json::object();
            d["content"] = cur;
            if (!running || !send_all(fd, event(d, ""))) return false;
            cur.clear();
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
        }
    }
    if (!cur.empty()) {
        Json d = Json::object();
        d["content"] = cur;
        return send_all(fd, event(d, ""));
    }
    return true;
}

bool tool_call(int fd, const std::string& id, const std::string& name, const Json& args) {
    Json fn = Json::object();
    fn["name"] = name;
    fn["arguments"] = args.dump();
    Json call = Json::object();
    call["index"] = 0;
    call["id"] = id;
    call["type"] = "function";
    call["function"] = fn;
    Json calls = Json::array();
    calls.push_back(call);
    Json d = Json::object();
    d["tool_calls"] = calls;
    return send_all(fd, event(d, ""));
}

size_t count(const std::string& s, const std::string& what) {
    size_t n = 0;
    for (size_t p = s.find(what); p != std::string::npos; p = s.find(what, p + what.size())) n++;
    return n;
}

// One streamed answer per connection. The agent's turn is picked by how many
// tool results its request carries: read the settings, edit them, then say
// what changed. Anything else (the title) gets a short text.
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
    send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n");
    std::string finish = "stop";
    if (req.find("\"tools\"") == std::string::npos) {
        Json d = Json::object();
        d["content"] = "Turn on USB 3.0 for homebrew";
        send_all(fd, event(d, ""));
    } else {
        size_t done = count(req, "\"role\":\"tool\"") + count(req, "\"role\": \"tool\"");
        std::this_thread::sleep_for(std::chrono::milliseconds(500));   // the model thinks
        if (done == 0) {
            stream_text(fd, "I'll look at Atmosphère's system settings first.", 45);
            Json a = Json::object();
            a["filePath"] = kSettingsPath;
            tool_call(fd, "call_read", "read", a);
            finish = "tool_calls";
        } else if (done == 1) {
            stream_text(fd, "USB 3.0 is off by default. Turning it on in the [usb] section:", 45);
            Json a = Json::object();
            a["filePath"] = kSettingsPath;
            a["oldString"] = "; usb30_force_enabled = u8!0x0";
            a["newString"] = "usb30_force_enabled = u8!0x1";
            tool_call(fd, "call_edit", "edit", a);
            finish = "tool_calls";
        } else {
            stream_text(fd,
                        "Done. **USB 3.0** is now on for homebrew, in `/atmosphere/config/system_settings.ini`:\n\n"
                        "```ini\n[usb]\nusb30_force_enabled = u8!0x1\n```\n\n"
                        "* Restart the console so Atmosphère reads it again.\n"
                        "* USB 3.0 can disturb wireless controllers nearby; set it back to `u8!0x0`, or use `/undo`, "
                        "if they lag.\n",
                        35);
        }
    }
    send_all(fd, event(Json::object(), finish));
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

// Draws frames in real time (about 60 a second, as on the console) and keeps
// one every 66 ms when the picture changed; an unchanged one lengthens the
// last.
struct Recorder {
    App& app;
    SDL_Renderer* ren;
    SDL_Surface* surface;
    std::string dir;
    std::vector<uint32_t> last;
    std::vector<std::pair<std::string, int64_t>> frames;   // file, when it was shown
    int64_t next_shot = 0;
    bool failed = false;

    void frame() {
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
        app.update();
        app.render();
        SDL_RenderPresent(ren);
        int64_t t = now_ms();
        if (t < next_shot) return;
        next_shot = t + 66;
        int w = surface->w, h = surface->h, pitch = surface->pitch / 4;
        const uint32_t* px = (const uint32_t*)surface->pixels;
        std::vector<uint32_t> cur((size_t)w * h);
        for (int y = 0; y < h; y++) memcpy(&cur[(size_t)y * w], px + (size_t)y * pitch, (size_t)w * 4);
        if (cur == last) return;
        last.swap(cur);
        img::Image im;
        im.w = w;
        im.h = h;
        im.px.resize((size_t)w * h);
        for (size_t i = 0; i < im.px.size(); i++) im.px[i] = img::to_pixel(last[i] | 0xFF000000u);
        char name[32];
        snprintf(name, sizeof name, "%04d.png", (int)frames.size());
        std::string png = img::png_encode(im);
        FILE* f = fopen((dir + "/" + name).c_str(), "wb");
        if (!f || fwrite(png.data(), 1, png.size(), f) != png.size()) failed = true;
        if (f) fclose(f);
        frames.push_back({name, t});
    }
    void hold(int ms) {
        int64_t end = now_ms() + ms;
        while (now_ms() < end) frame();
    }
    bool until(const std::function<bool()>& done, int timeout_ms) {
        int64_t end = now_ms() + timeout_ms;
        while (now_ms() < end) {
            if (done()) return true;
            frame();
        }
        return false;
    }
    void type(const std::string& text, int ms) {
        for (size_t i = 0; i < text.size();) {
            size_t n = 1;
            unsigned char c = (unsigned char)text[i];
            if (c >= 0xF0) n = 4;
            else if (c >= 0xE0) n = 3;
            else if (c >= 0xC0) n = 2;
            app.text_input(text.substr(i, n));
            i += n;
            hold(ms);
        }
    }
    void press(Btn b, int after_ms) {
        app.press(b);
        frame();
        app.release(b);
        hold(after_ms);
    }
    bool finish() {
        if (frames.empty()) return false;
        std::string list;
        int64_t end = now_ms();
        for (size_t i = 0; i < frames.size(); i++) {
            int64_t until_t = i + 1 < frames.size() ? frames[i + 1].second : end;
            list += frames[i].first + " " + std::to_string(std::max<int64_t>(20, until_t - frames[i].second)) + "\n";
        }
        FILE* f = fopen((dir + "/frames.txt").c_str(), "wb");
        if (!f) return false;
        fwrite(list.data(), 1, list.size(), f);
        fclose(f);
        return !failed;
    }
};

}  // namespace

bool prepare(const std::string& data_dir, std::string* err) {
    int port = start_server();
    if (!port) {
        if (err) *err = "cannot start the scripted model";
        return false;
    }
    std::string cfg = "{\n  \"model\": \"demo/agent\",\n  \"small_model\": \"demo/agent\",\n  \"autoupdate\": false,\n"
                      "  \"provider\": {\"demo\": {\"name\": \"Demo\", \"needs_key\": false,\n"
                      "    \"options\": {\"baseURL\": \"http://127.0.0.1:" + std::to_string(port) + "/v1\"},\n"
                      "    \"models\": {\"agent\": {\"name\": \"Scripted demo\", \"tool_call\": true}}}}\n}\n";
    vfs::mkdirs(data_dir + "/sessions");
    if (!vfs::write_file(data_dir + "/opencodenx.json", cfg, false, err)) return false;
    vfs::mkdirs("/atmosphere/config");
    if (!vfs::write_file(kSettingsPath, kSettings, false, err)) return false;
    return true;
}

int run(Engine& eng, App& app, SDL_Renderer* ren, SDL_Surface* surface, const std::string& out_dir) {
    Recorder r{app, ren, surface, out_dir};
    r.hold(1800);                                                     // the home screen
    r.type("Turn on USB 3.0 for homebrew in Atmosphère's settings", 40);
    r.hold(600);
    app.key_enter(false);
    // The agent reads the file, then asks before it edits system data.
    bool asked = r.until([&] { return !eng.pending_permissions().empty(); }, 20000);
    if (!asked) fprintf(stderr, "tour: the agent never asked to edit\n");
    r.hold(2600);
    r.press(Btn::A, 300);                                             // allow once
    r.until([&] { return !app.session().empty() && !eng.busy(app.session()); }, 20000);
    r.hold(2400);
    // The commands, the sessions, another theme, Phone & PC in it, and the
    // theme back.
    r.press(Btn::X, 1600);
    r.press(Btn::B, 300);
    r.press(Btn::Y, 1600);
    r.press(Btn::B, 300);
    app.open("themes");
    r.hold(700);
    r.press(Btn::Down, 600);
    r.press(Btn::A, 1500);                                            // Tokyo Night
    app.open("phone");
    r.hold(2200);
    r.press(Btn::B, 300);
    app.open("themes");
    r.hold(500);
    r.press(Btn::Up, 400);
    r.press(Btn::A, 1200);
    bool ok = r.finish();
    printf("%s: %zu frames\n", out_dir.c_str(), r.frames.size());
    return ok && asked ? 0 : 1;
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

}  // namespace oc::ui::tour
#endif
