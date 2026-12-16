// miniapp.cpp: the runtime of the homebrew apps the agent writes (see
// miniapp.hpp): files, fonts, the ui kit, storage, http, and the .nro build. The script bindings are in
// miniapp_lua.cpp and miniapp_js.cpp.
#include "miniapp_impl.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "http.hpp"
#include "nro.hpp"
#include "updater.hpp"
#include "../platform/platform.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "zip.hpp"

namespace oc::miniapp {

namespace {

// OpenCode's dark colours.
constexpr uint32_t kBg = 0xFF0A0A0A, kSurface = 0xFF161616, kBorder = 0xFF2A2A2A, kText = 0xFFEEEEEE,
                   kMuted = 0xFF808080, kAccent = 0xFFFAB283, kError = 0xFFE06C75;
constexpr int kRowH = 56, kGap = 12, kLabelPx = 26;

struct Name { const char* name; uint32_t bit; };
const Name kButtons[] = {{"a", B_A},         {"b", B_B},         {"x", B_X},         {"y", B_Y},
                         {"l", B_L},         {"r", B_R},         {"zl", B_ZL},       {"zr", B_ZR},
                         {"plus", B_PLUS},   {"minus", B_MINUS}, {"left", B_LEFT},   {"up", B_UP},
                         {"right", B_RIGHT}, {"down", B_DOWN},   {"lstick", B_LSTICK}, {"rstick", B_RSTICK},
                         {"+", B_PLUS},      {"-", B_MINUS}};

std::string number_text(double v) {
    char b[48];
    if (std::fabs(v - std::round(v)) < 1e-9 && std::fabs(v) < 1e15) snprintf(b, sizeof b, "%lld", (long long)std::llround(v));
    else {
        snprintf(b, sizeof b, "%.3f", v);
        std::string s = b;
        while (!s.empty() && s.back() == '0') s.pop_back();
        if (!s.empty() && s.back() == '.') s.pop_back();
        return s;
    }
    return b;
}

std::mutex g_mu;
std::vector<std::pair<const void*, size_t>> g_system_fonts;

const std::string& mono_bytes() {
    static std::string bytes;
    static std::once_flag once;
    std::call_once(once, [] { zip::read_bundled("romfs:/fonts/JetBrainsMono-Regular.ttf", bytes); });
    return bytes;
}

}  // namespace

uint32_t button_bit(const std::string& name) {
    std::string n = to_lower(trim(name));
    for (const auto& b : kButtons)
        if (n == b.name) return b.bit;
    return 0;
}

std::string button_names(uint32_t bits) {
    std::string out;
    for (int i = 0; i < 16; i++)
        if (bits & kButtons[i].bit) out += (out.empty() ? "" : "+") + std::string(kButtons[i].name);
    return out;
}

uint32_t color_from_number(int64_t v) {
    uint32_t c = (uint32_t)v;
    return v >= 0 && v <= 0xFFFFFF ? (c | 0xFF000000u) : c;
}

bool color_from_string(std::string_view s, uint32_t& out) {
    if (s.empty() || s[0] != '#') return false;
    std::string h(s.substr(1));
    for (char c : h)
        if (!isxdigit((unsigned char)c)) return false;
    if (h.size() == 3) h = {h[0], h[0], h[1], h[1], h[2], h[2]};
    if (h.size() == 6) {
        out = 0xFF000000u | (uint32_t)strtoul(h.c_str(), nullptr, 16);
        return true;
    }
    if (h.size() == 8) {   // CSS order: #rrggbbaa
        uint32_t v = (uint32_t)strtoul(h.c_str(), nullptr, 16);
        out = (v >> 8) | ((v & 0xFF) << 24);
        return true;
    }
    return false;
}

// ── Apps on the SD card ──

std::string Info::lang() const { return ends_with(to_lower(main), ".js") ? "js" : "lua"; }

std::string apps_root() { return "/switch"; }

std::string Info::storage() const { return "/config/" + id + "/storage.json"; }

bool read_info(const std::string& dir, Info& out, std::string* err) {
    out = Info();
    out.dir = dir;
    // /switch/<id>/source builds /switch/<id>/<id>.nro; any other folder
    // builds /switch/<folder>/<folder>.nro.
    std::string folder = vfs::basename(dir) == "source" ? vfs::dirname(dir) : "";
    out.id = vfs::basename(folder.empty() ? dir : folder);
    out.nro = folder.empty() ? vfs::join(vfs::join(apps_root(), out.id), out.id + ".nro") : vfs::join(folder, out.id + ".nro");
    out.name = out.id;
    std::string text, perr;
    if (vfs::read_file(vfs::join(dir, "app.json"), text, 1 << 20)) {
        Json j;
        if (!Json::parse(text, j, &perr) || !j.is_object()) {
            if (err) *err = "app.json: " + (perr.empty() ? std::string("not a JSON object") : perr);
            return false;
        }
        out.name = j["name"].str(out.name);
        out.author = j["author"].str(out.author);
        out.version = j["version"].str(out.version);
        out.description = j["description"].str();
        out.main = j["main"].str("");
    }
    if (out.main.empty()) out.main = vfs::is_file(vfs::join(dir, "main.js")) && !vfs::is_file(vfs::join(dir, "main.lua")) ? "main.js" : "main.lua";
    if (!vfs::is_file(vfs::join(dir, out.main))) {
        if (err) *err = vfs::join(dir, out.main) + " is missing";
        return false;
    }
    return true;
}

std::vector<Info> list(const std::string& root) {
    std::vector<Info> out;
    std::vector<vfs::Entry> ents;
    vfs::list_dir(root, ents);
    for (const auto& e : ents) {
        Info i;
        std::string src = vfs::join(vfs::join(root, e.name), "source");
        if (e.is_dir && vfs::is_file(vfs::join(src, "app.json")) && read_info(src, i)) out.push_back(i);
    }
    std::sort(out.begin(), out.end(), [](const Info& a, const Info& b) { return to_lower(a.name) < to_lower(b.name); });
    return out;
}

bool find(const std::string& root, const std::string& cwd, const std::string& what, Info& out, std::string* err) {
    std::string w = trim(what);
    if (w.empty()) {
        if (err) *err = "name the app (its id, its name, its folder or its .nro)";
        return false;
    }
    if (w.find('/') != std::string::npos) {
        std::string p = vfs::normalize(cwd, w);
        if (vfs::is_file(p) && vfs::extension(p) == ".nro") {
            std::string src = nro_source_dir(p);
            if (src.empty()) {
                if (err) *err = p + " has no sources next to it (" + vfs::join(vfs::dirname(p), "source") + "); only apps made here can be run or built";
                return false;
            }
            return read_info(src, out, err);
        }
        if (vfs::is_file(p) && (ends_with(p, "/app.json") || ends_with(p, ".lua") || ends_with(p, ".js"))) p = vfs::dirname(p);
        if (!vfs::is_file(vfs::join(p, "app.json")) && vfs::is_file(vfs::join(p, "source/app.json"))) p = vfs::join(p, "source");
        return read_info(p, out, err);
    }
    std::string dir = vfs::join(vfs::join(root, w), "source");
    if (vfs::is_dir(dir)) return read_info(dir, out, err);
    for (const auto& i : list(root))
        if (to_lower(i.name) == to_lower(w)) {
            out = i;
            return true;
        }
    if (err) *err = "no app called \"" + w + "\" with sources in " + root + "/<id>/source";
    return false;
}

bool load_files(const std::string& dir, Files& out, std::string* err) {
    out.clear();
    size_t total = 0;
    std::vector<std::string> todo = {""};
    while (!todo.empty()) {
        std::string rel = todo.back();
        todo.pop_back();
        std::vector<vfs::Entry> ents;
        if (!vfs::list_dir(rel.empty() ? dir : vfs::join(dir, rel), ents, err)) return false;
        for (const auto& e : ents) {
            if (e.name.empty() || e.name[0] == '.') continue;
            std::string r = rel.empty() ? e.name : rel + "/" + e.name;
            if (e.is_dir) {
                todo.push_back(r);
                continue;
            }
            if (r == "storage.json" || r == "screenshot.png" || vfs::extension(r) == ".nro") continue;   // not its code
            if (out.size() >= 500 || total + e.size > (16u << 20)) {
                if (err) *err = "the app is too large (more than 500 files or 16 MB)";
                return false;
            }
            std::string data;
            if (!vfs::read_file(vfs::join(dir, r), data, 16u << 20, err)) return false;
            total += data.size();
            out[r] = std::move(data);
        }
    }
    return true;
}

std::string new_id(const std::string& root, const std::string& name) {
    std::string id;
    for (char c : to_lower(trim(name))) {
        if (isalnum((unsigned char)c)) id += c;
        else if (!id.empty() && id.back() != '-') id += '-';
    }
    while (!id.empty() && id.back() == '-') id.pop_back();
    if (id.empty()) id = "app";
    // A folder of its own: never one another app already has.
    std::string base = id;
    for (int n = 2; vfs::exists(vfs::join(root, id)) || id == "opencodenx"; n++) id = base + "-" + std::to_string(n);
    return id;
}

bool create(const std::string& root, const std::string& name, const std::string& lang, Info& out, std::string* err) {
    std::string id = new_id(root, name);
    std::string dir = vfs::join(vfs::join(root, id), "source");
    bool js = lang == "js" || lang == "javascript";
    Json meta = Json::object();
    meta["name"] = trim(name).empty() ? id : trim(name);
    meta["author"] = "OpenCodeNX";
    meta["version"] = "1.0.0";
    meta["main"] = js ? "main.js" : "main.lua";
    std::string title = meta["name"].str();
    std::string code;
    if (js) {
        code = "// " + title + ": a homebrew app made with OpenCodeNX. + and - together quit.\n"
               "let count = storage.get(\"count\", 0);\n\n"
               "function update(dt) {}\n\n"
               "function draw() {\n"
               "  ui.title(" + Json(title).dump() + ");\n"
               "  ui.text(\"Count: \" + count);\n"
               "  if (ui.button(\"Add one\")) storage.set(\"count\", ++count);\n"
               "  if (ui.button(\"Reset\")) storage.set(\"count\", count = 0);\n"
               "}\n";
    } else {
        code = "-- " + title + ": a homebrew app made with OpenCodeNX. + and - together quit.\n"
               "local count = storage.get(\"count\", 0)\n\n"
               "function update(dt) end\n\n"
               "function draw()\n"
               "  ui.title(" + Json(title).dump() + ")\n"
               "  ui.text(\"Count: \" .. count)\n"
               "  if ui.button(\"Add one\") then count = count + 1; storage.set(\"count\", count) end\n"
               "  if ui.button(\"Reset\") then count = 0; storage.set(\"count\", count) end\n"
               "end\n";
    }
    if (!vfs::mkdirs(dir, err) || !vfs::write_file(vfs::join(dir, "app.json"), meta.dump(2) + "\n", false, err) ||
        !vfs::write_file(vfs::join(dir, meta["main"].str()), code, false, err))
        return false;
    return read_info(dir, out, err);
}

// ── Fonts ──

void add_system_font(const void* data, size_t size) {
    std::lock_guard<std::mutex> l(g_mu);
    g_system_fonts.push_back({data, size});
}

std::unique_ptr<Fonts> make_fonts() {
    auto f = std::make_unique<Fonts>();
    std::vector<std::pair<const void*, size_t>> sys;
    {
        std::lock_guard<std::mutex> l(g_mu);
        sys = g_system_fonts;
    }
    const std::string& mono = mono_bytes();
    for (const auto& s : sys) f->ui.add((const uint8_t*)s.first, s.second);
    if (!mono.empty()) {
        f->ui.add((const uint8_t*)mono.data(), mono.size());
        f->mono.add((const uint8_t*)mono.data(), mono.size());
    }
    for (const auto& s : sys) f->mono.add((const uint8_t*)s.first, s.second);
    return f;
}

// ── The runtime ──

Runtime::Runtime(Fonts& fonts) : fonts_(fonts), screen_(kWidth, kHeight), impl_(std::make_unique<Impl>(*this)) {
    screen_.clear(kBg);
}

Runtime::~Runtime() { stop(); }

void Runtime::Impl::print(const std::string& line) {
    if (log_lines >= 400) return;
    if (++log_lines == 400) {
        log += "(more lines were dropped)\n";
        return;
    }
    log += line;
    log += '\n';
}

const std::string* Runtime::Impl::file(const std::string& path) const {
    std::string p = path;
    while (starts_with(p, "./")) p = p.substr(2);
    while (!p.empty() && p[0] == '/') p = p.substr(1);
    auto it = files.find(p);
    return it == files.end() ? nullptr : &it->second;
}

bool Runtime::start(const Info& info, Files files, const std::string& storage_path, std::string* err) {
    Impl& I = *impl_;
    I.info = info;
    I.files = std::move(files);
    I.storage_path = storage_path;
    std::string text;
    if (!storage_path.empty() && vfs::read_file(storage_path, text, 16u << 20)) {
        Json j;
        if (Json::parse(text, j) && j.is_object()) I.storage = j;
    }
    const std::string* src = I.file(info.main);
    std::string e;
    if (!src) e = info.main + " is missing";
    else {
        I.script = info.lang() == "js" ? make_js(I) : make_lua(I);
        I.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        if (!I.script) e = "the script engine failed to start (out of memory?)";
        else if (I.script->run_main(info.main, *src, e)) I.script->call("init", -1, e);
    }
    if (!e.empty()) {
        error_ = e;
        I.dead = true;
        if (err) *err = e;
        return false;
    }
    return true;
}

void Runtime::stop() {
    if (impl_) impl_->save();
}

std::string Runtime::take_log() {
    std::string s;
    s.swap(impl_->log);
    impl_->log_lines = 0;
    return s;
}

std::string Runtime::ui_text() const { return join(impl_->ui.lines, "\n"); }

void Runtime::frame(const Pad& pad, double dt) {
    Impl& I = *impl_;
    frames_++;
    I.prev = I.pad;
    I.pad = pad;
    I.down = pad.held & ~I.prev.held;
    I.up = I.prev.held & ~pad.held;
    I.tap = false;
    if (pad.touching && !I.was_touching) {
        I.touch_start_x = pad.tx;
        I.touch_start_y = pad.ty;
    } else if (!pad.touching && I.was_touching) {
        int dx = I.prev.tx - I.touch_start_x, dy = I.prev.ty - I.touch_start_y;
        if (dx * dx + dy * dy < 24 * 24) {
            I.tap = true;
            I.tap_x = I.prev.tx;
            I.tap_y = I.prev.ty;
        }
    }
    I.was_touching = pad.touching;
    // Menu presses repeat while a direction is held.
    const uint32_t dirs[4] = {B_UP, B_DOWN, B_LEFT, B_RIGHT};
    I.nav = I.down;
    for (int k = 0; k < 4; k++) {
        if (!(pad.held & dirs[k])) {
            I.held_for[k] = 0;
            continue;
        }
        if (I.down & dirs[k]) {
            I.held_for[k] = 0;
            I.next_repeat[k] = 0.4;
            continue;
        }
        I.held_for[k] += dt;
        if (I.held_for[k] >= I.next_repeat[k]) {
            I.nav |= dirs[k];
            I.next_repeat[k] += 0.08;
        }
    }
    // The ui kit's frame.
    auto& u = I.ui;
    u.prev_count = u.count;
    u.count = 0;
    u.lines.clear();
    u.x = 64;
    u.w = kWidth - 128;
    u.top = u.y = 48;
    u.want_top = u.want_bottom = -1;
    if (u.prev_count > 0) {
        if (I.nav & B_UP) u.focus = (u.focus + u.prev_count - 1) % u.prev_count;
        if (I.nav & B_DOWN) u.focus = (u.focus + 1) % u.prev_count;
        if (u.focus >= u.prev_count) u.focus = u.prev_count - 1;
    }
    u.act = I.down & B_A;
    u.lr = ((I.nav & B_RIGHT) ? 1 : 0) - ((I.nav & B_LEFT) ? 1 : 0);
    I.time += dt;

    if (!I.dead) {
        std::string e;
        I.deadline = std::chrono::steady_clock::now() + std::chrono::microseconds((int64_t)(frame_budget_s * 1e6));
        if (I.script->call("update", dt, e)) {
            screen_.unclip();
            screen_.clear(kBg);
            I.deadline = std::chrono::steady_clock::now() + std::chrono::microseconds((int64_t)(frame_budget_s * 1e6));
            I.script->call("draw", -1, e);
        }
        if (!e.empty()) {
            error_ = e;
            I.dead = true;
            I.print("error: " + e);
        }
        // Keep the focused widget on the screen.
        if (u.want_top >= 0) {
            if (u.want_bottom - u.scroll > kHeight - 24) u.scroll = u.want_bottom - (kHeight - 24);
            if (u.want_top - u.scroll < 24) u.scroll = std::max(0, u.want_top - 24);
        } else if (u.count == 0) {
            u.scroll = 0;
        }
    }
    if (I.dead) {
        screen_.unclip();
        screen_.clear(kBg);
        auto& f = I.font(false);
        f.draw(screen_, 64, 64, I.info.name + " stopped", 40, kError);
        int y = 64 + f.line(40) + 16;
        for (const auto& l : f.wrap(error_, 24, kWidth - 128)) {
            if (y > kHeight - 100) break;
            f.draw(screen_, 64, y, l, 24, kText);
            y += f.line(24);
        }
        f.draw(screen_, 64, kHeight - 64, "+ and - together go back", 22, kMuted);
    }
    if (show_hint && I.time < 2.5) {
        auto& f = I.font(false);
        const char* hint = "+ and - together go back";
        int w = f.width(hint, 20) + 32;
        screen_.fill((kWidth - w) / 2, kHeight - 60, w, 40, 0xE0161616);
        screen_.frame((kWidth - w) / 2, kHeight - 60, w, 40, kBorder);
        f.draw(screen_, (kWidth - w) / 2 + 16, kHeight - 60 + (40 - f.line(20)) / 2, hint, 20, kMuted);
    }
    I.since_save += dt;
    if (I.storage_dirty && I.since_save > 5) I.save();
    if (I.quit_asked) quit_ = true;
}

// ── gfx ──

int Runtime::Impl::text(int x, int y, const std::string& s, int size, uint32_t color, bool mono, int max_w) {
    size = std::clamp(size, 6, 400);
    auto& f = font(mono);
    int end = x;
    size_t start = 0;
    while (true) {
        size_t nl = s.find('\n', start);
        std::string line = s.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
        end = f.draw(screen(), x, y, line, size, color, max_w);
        if (nl == std::string::npos) break;
        start = nl + 1;
        y += f.line(size);
    }
    return end;
}

int Runtime::Impl::measure(const std::string& s, int size, bool mono) {
    size = std::clamp(size, 6, 400);
    int w = 0;
    for (const auto& l : split(s, '\n')) w = std::max(w, font(mono).width(l, size));
    return w;
}

bool Runtime::Impl::image_size(const std::string& path, int& w, int& h, std::string& err) {
    auto it = images.find(path);
    if (it == images.end()) {
        const std::string* data = file(path);
        if (!data) {
            err = path + ": no such file in the app";
            return false;
        }
        img::Image im;
        if (!img::png_decode(*data, im, &err)) {
            err = path + ": " + err;
            return false;
        }
        if (images.size() > 64) images.clear();
        it = images.emplace(path, std::move(im)).first;
    }
    w = it->second.w;
    h = it->second.h;
    return true;
}

bool Runtime::Impl::image(const std::string& path, int x, int y, int w, int h, int alpha, std::string& err) {
    int iw, ih;
    if (!image_size(path, iw, ih, err)) return false;
    screen().blit(images[path], x, y, w > 0 ? w : iw, h > 0 ? h : ih, (uint8_t)std::clamp(alpha, 0, 255));
    return true;
}

// ── The ui kit ──

int Runtime::Impl::widget(int h, bool& focused, bool& activated, bool focusable) {
    int top = ui.y;
    ui.y += h + kGap;
    focused = activated = false;
    if (!focusable) return top - ui.scroll;
    int idx = ui.count++;
    int dy = top - ui.scroll;
    if (tap && tap_x >= ui.x && tap_x < ui.x + ui.w && tap_y >= dy && tap_y < dy + h) {
        ui.focus = idx;
        activated = true;
    }
    focused = idx == ui.focus;
    if (focused) {
        if (ui.act) activated = true;
        ui.want_top = top;
        ui.want_bottom = top + h;
    }
    return dy;
}

void Runtime::Impl::box(int top, int h, bool focused) {
    screen().fill(ui.x, top, ui.w, h, kSurface);
    screen().frame(ui.x, top, ui.w, h, focused ? kAccent : kBorder, focused ? 2 : 1);
}

void Runtime::Impl::ui_panel(int x, int y, int w) {
    ui.x = x;
    ui.top = ui.y = y;
    ui.w = std::max(80, w);
}

void Runtime::Impl::ui_title(const std::string& s) {
    bool f, a;
    int top = widget(font(false).line(40), f, a, false);
    font(false).draw(screen(), ui.x, top, s, 40, kText, ui.w);
    ui.lines.push_back("# " + s);
}

void Runtime::Impl::ui_text(const std::string& s, uint32_t color) {
    auto& f = font(false);
    auto lines = f.wrap(s, 24, ui.w);
    bool fo, a;
    int top = widget((int)lines.size() * f.line(24) - kGap / 2, fo, a, false);
    for (const auto& l : lines) {
        f.draw(screen(), ui.x, top, l, 24, color);
        top += f.line(24);
    }
    ui.lines.push_back(s);
}

bool Runtime::Impl::ui_button(const std::string& s) {
    bool f, a;
    int top = widget(kRowH, f, a);
    box(top, kRowH, f);
    auto& ft = font(false);
    ft.draw(screen(), ui.x + 20, top + (kRowH - ft.line(kLabelPx)) / 2, ft.fit(s, kLabelPx, ui.w - 40), kLabelPx, f ? kAccent : kText);
    ui.lines.push_back(std::string(f ? "> " : "  ") + "[" + s + "]");
    return a;
}

bool Runtime::Impl::ui_toggle(const std::string& s, bool v) {
    bool f, a;
    int top = widget(kRowH, f, a);
    if (a) v = !v;
    box(top, kRowH, f);
    auto& ft = font(false);
    ft.draw(screen(), ui.x + 20, top + (kRowH - ft.line(kLabelPx)) / 2, ft.fit(s, kLabelPx, ui.w - 140), kLabelPx, kText);
    int tx = ui.x + ui.w - 84, ty = top + 14;
    screen().fill(tx, ty, 64, 28, v ? kAccent : 0xFF303030);
    screen().fill(v ? tx + 40 : tx + 4, ty + 4, 20, 20, v ? kBg : kText);
    ui.lines.push_back(std::string(f ? "> " : "  ") + (v ? "[x] " : "[ ] ") + s);
    return v;
}

double Runtime::Impl::ui_slider(const std::string& s, double v, double lo, double hi, double step) {
    if (hi < lo) std::swap(lo, hi);
    if (step <= 0) step = (hi - lo) / 20;
    if (step <= 0) step = 1;
    bool f, a;
    int top = widget(kRowH, f, a);
    int track_x = ui.x + ui.w / 2, track_w = ui.w / 2 - 32;
    if (f && ui.lr) v += ui.lr * step;
    if (a && tap && tap_x >= track_x - 12 && hi > lo) {
        double t = std::clamp((double)(tap_x - track_x) / track_w, 0.0, 1.0);
        v = lo + std::round(t * (hi - lo) / step) * step;
    }
    v = std::clamp(v, lo, hi);
    box(top, kRowH, f);
    auto& ft = font(false);
    std::string label = ft.fit(s, kLabelPx, ui.w / 2 - 140);
    int x = ft.draw(screen(), ui.x + 20, top + (kRowH - ft.line(kLabelPx)) / 2, label, kLabelPx, kText);
    ft.draw(screen(), std::max(x + 16, track_x - 110), top + (kRowH - ft.line(22)) / 2, number_text(v), 22, kMuted);
    double t = hi > lo ? (v - lo) / (hi - lo) : 0;
    int cy = top + kRowH / 2;
    screen().fill(track_x, cy - 2, track_w, 4, 0xFF303030);
    screen().fill(track_x, cy - 2, (int)(track_w * t), 4, kAccent);
    screen().fill(track_x + (int)(track_w * t) - 6, cy - 12, 12, 24, f ? kAccent : kText);
    ui.lines.push_back(std::string(f ? "> " : "  ") + s + ": " + number_text(v) + " (" + number_text(lo) + " to " + number_text(hi) + ")");
    return v;
}

int Runtime::Impl::ui_choice(const std::string& s, const std::vector<std::string>& options, int index) {
    int n = (int)options.size();
    bool f, a;
    int top = widget(kRowH, f, a);
    if (n > 0) {
        index = std::clamp(index, 0, n - 1);
        if (f && ui.lr) index = (index + ui.lr + n) % n;
        else if (a) index = (index + 1) % n;
    }
    box(top, kRowH, f);
    auto& ft = font(false);
    ft.draw(screen(), ui.x + 20, top + (kRowH - ft.line(kLabelPx)) / 2, ft.fit(s, kLabelPx, ui.w / 2 - 40), kLabelPx, kText);
    std::string opt = n ? "\xE2\x80\xB9 " + options[index] + " \xE2\x80\xBA" : "(none)";
    opt = ft.fit(opt, kLabelPx, ui.w / 2 - 40);
    ft.draw(screen(), ui.x + ui.w - 20 - ft.width(opt, kLabelPx), top + (kRowH - ft.line(kLabelPx)) / 2, opt, kLabelPx,
            f ? kAccent : kText);
    ui.lines.push_back(std::string(f ? "> " : "  ") + s + ": " + (n ? options[index] : "(none)") + " (" +
                       std::to_string(n ? index + 1 : 0) + " of " + std::to_string(n) + ")");
    return index;
}

std::string Runtime::Impl::ui_input(const std::string& s, const std::string& value) {
    bool f, a;
    int top = widget(kRowH, f, a);
    std::string v = value;
    if (a) {
        std::string out;
        if (rt.keyboard && rt.keyboard(s, value, out)) v = out;
    }
    box(top, kRowH, f);
    auto& ft = font(false);
    ft.draw(screen(), ui.x + 20, top + (kRowH - ft.line(kLabelPx)) / 2, ft.fit(s, kLabelPx, ui.w / 2 - 40), kLabelPx, kText);
    int bx = ui.x + ui.w / 2, bw = ui.w / 2 - 12;
    screen().fill(bx, top + 8, bw, kRowH - 16, kBg);
    screen().frame(bx, top + 8, bw, kRowH - 16, f ? kAccent : kBorder);
    ft.draw(screen(), bx + 12, top + (kRowH - ft.line(24)) / 2, ft.fit(v, 24, bw - 24), 24, v.empty() ? kMuted : kText);
    ui.lines.push_back(std::string(f ? "> " : "  ") + s + ": \"" + v + "\"");
    return v;
}

void Runtime::Impl::ui_separator() {
    int top = ui.y - ui.scroll;
    screen().fill(ui.x, top, ui.w, 1, kBorder);
    ui.y += 1 + kGap;
}

// ── storage ──

void Runtime::Impl::storage_set(const std::string& key, Json v) {
    storage[key] = std::move(v);
    storage_dirty = true;
}

void Runtime::Impl::storage_remove(const std::string& key) {
    if (storage.erase(key)) storage_dirty = true;
}

void Runtime::Impl::save() {
    if (!storage_dirty || storage_path.empty() || !rt.save_storage) return;
    vfs::mkdirs(vfs::dirname(storage_path));
    vfs::write_file_atomic(storage_path, storage.dump(2) + "\n");
    storage_dirty = false;
    since_save = 0;
}

// ── http ──

Runtime::Impl::Reply Runtime::Impl::http(const std::string& method, const std::string& url, const std::string& body,
                                         const std::string& type) {
    Reply r;
    if (!starts_with(url, "http://") && !starts_with(url, "https://")) {
        r.error = "only http:// and https:// addresses";
        return r;
    }
    std::string why;
    if (rt.net_check && !rt.net_check(method, url, &why)) {
        r.error = why.empty() ? "the request was turned down" : why;
        return r;
    }
    http::Request q;
    q.method = method;
    q.url = url;
    q.body = body;
    q.timeout_sec = 30;
    q.max_body = 8u << 20;
    if (!type.empty()) q.headers.push_back({"Content-Type", type});
    auto resp = http::perform(q);
    r.status = resp.status;
    r.body = std::move(resp.body);
    r.error = resp.error;
    return r;
}

// ── Export ──

namespace {

constexpr char kMagic[8] = {'O', 'C', 'N', 'X', 'A', 'P', 'P', '1'};

uint32_t le32(const std::string& s, size_t at) {
    uint32_t v = 0;
    for (int i = 3; i >= 0; i--) v = (v << 8) | (unsigned char)s[at + i];
    return v;
}
uint64_t le64(const std::string& s, size_t at) { return le32(s, at) | ((uint64_t)le32(s, at + 4) << 32); }
void put_le32(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; i++) s += (char)((v >> (i * 8)) & 255);
}
void put_le64(std::string& s, uint64_t v) {
    put_le32(s, (uint32_t)v);
    put_le32(s, (uint32_t)(v >> 32));
}

void set_field(std::string& nacp, size_t at, size_t size, const std::string& text) {
    std::string t = utf8_truncate(text, size - 1);
    memset(&nacp[at], 0, size);
    memcpy(&nacp[at], t.data(), t.size());
}

}  // namespace

img::Image make_icon(const Info& info, const Files& files, Fonts& fonts) {
    auto it = files.find("icon.png");
    img::Image src;
    if (it != files.end() && img::png_decode(it->second, src) && src.w > 0 && src.h > 0) {
        // Cover the square, cut what sticks out.
        int side = std::min(src.w, src.h);
        img::Image crop;
        crop.w = crop.h = side;
        crop.px.resize((size_t)side * side);
        int ox = (src.w - side) / 2, oy = (src.h - side) / 2;
        for (int y = 0; y < side; y++)
            for (int x = 0; x < side; x++) crop.px[(size_t)y * side + x] = src.px[(size_t)(y + oy) * src.w + x + ox];
        img::Surface s(256, 256);
        s.clear(kBg);
        s.blit(img::scale(crop, 256, 256), 0, 0, 256, 256);
        return s.image();
    }
    // Drawn from the name: its initials on a colour picked by the id.
    const uint32_t colours[] = {0xFFFAB283, 0xFF5C9CF5, 0xFF7FD88F, 0xFFE06C75, 0xFFC792EA, 0xFF56B6C2, 0xFFF5A742};
    uint32_t h = 2166136261u;
    for (char c : info.id) h = (h ^ (unsigned char)c) * 16777619u;
    img::Surface s(256, 256);
    s.clear(kBg);
    s.fill(0, 0, 256, 200, colours[h % 7]);
    std::string initials;
    for (const auto& w : split(info.name, ' ')) {
        if (w.empty() || initials.size() >= 2) continue;
        size_t i = 0;
        uint32_t cp = utf8_next(w, i);
        if (cp < 0x80) initials += (char)toupper((int)cp);
        else initials += w.substr(0, i);
    }
    if (initials.empty()) initials = "?";
    int px = 120;
    int w = fonts.ui.width(initials, px);
    fonts.ui.draw(s, (256 - w) / 2, (200 - fonts.ui.line(px)) / 2, initials, px, kBg);
    std::string name = fonts.ui.fit(info.name, 24, 232);
    fonts.ui.draw(s, (256 - fonts.ui.width(name, 24)) / 2, 200 + (56 - fonts.ui.line(24)) / 2, name, 24, kText);
    return s.image();
}

bool build_nro(const std::string& base_nro, const Info& info, const Files& files, const std::string& out_vpath,
               std::string* err) {
    auto fail = [&](const std::string& m) {
        if (err) *err = m;
        return false;
    };
    // Read piece by piece: OpenCodeNX's .nro is tens of megabytes (Python
    // rides at its end, and the copy leaves it out).
    FILE* in = fopen(vfs::real(base_nro).c_str(), "rb");
    if (!in) return fail("cannot open " + base_nro);
    auto read_at = [&](uint64_t at, uint64_t n, std::string& out) {
        out.resize(n);
        return fseek(in, (long)at, SEEK_SET) == 0 && (n == 0 || fread(&out[0], 1, n, in) == n);
    };
    std::string head, aset_in, nacp;
    if (!read_at(0, 0x80, head) || head.compare(0x10, 4, "NRO0") != 0) {
        fclose(in);
        return fail(base_nro + " is not an .nro");
    }
    uint32_t nro_size = le32(head, 0x18);
    if (!read_at(nro_size, 56, aset_in) || aset_in.compare(0, 4, "ASET") != 0) {
        fclose(in);
        return fail(base_nro + " has no assets section (icon, NACP, romfs)");
    }
    fseek(in, 0, SEEK_END);
    uint64_t total = (uint64_t)ftell(in);
    uint64_t nacp_off = le64(aset_in, 24), nacp_size = le64(aset_in, 32);
    uint64_t romfs_off = le64(aset_in, 40), romfs_size = le64(aset_in, 48);
    if (nacp_size < 0x4000 || nacp_size > (1u << 20) || nro_size + nacp_off + nacp_size > total || nro_size + romfs_off + romfs_size > total ||
        !read_at(nro_size + nacp_off, nacp_size, nacp)) {
        fclose(in);
        return fail(base_nro + ": its assets section is damaged");
    }
    for (int lang = 0; lang < 16; lang++) {
        set_field(nacp, lang * 0x300, 0x200, info.name);
        set_field(nacp, lang * 0x300 + 0x200, 0x100, info.author);
    }
    set_field(nacp, 0x3060, 0x10, info.version);
    std::string icon;
    auto jpg = files.find("icon.jpg");
    if (jpg != files.end()) icon = jpg->second;
    else {
        auto fonts = make_fonts();
        icon = img::jpeg_encode(make_icon(info, files, *fonts), 92);
    }
    // The app's files, packed and compressed; app.json also says its id
    // (where it keeps its data: /config/<id>).
    std::string pack;
    put_le32(pack, (uint32_t)files.size() + (files.count("app.json") ? 0 : 1));
    auto add = [&](const std::string& name, const std::string& data) {
        put_le32(pack, (uint32_t)name.size());
        pack += name;
        put_le32(pack, (uint32_t)data.size());
        pack += data;
    };
    for (const auto& [name, data] : files) {
        if (name != "app.json") add(name, data);
    }
    auto meta_it = files.find("app.json");
    Json meta = meta_it == files.end() ? Json::object() : Json::parse_or(meta_it->second, Json::object());
    if (!meta.is_object()) meta = Json::object();
    meta["id"] = info.id;
    meta["name"] = info.name;
    meta["main"] = info.main;
    add("app.json", meta.dump(2) + "\n");
    std::string payload;
    if (!zip::gzip(pack, payload)) {
        fclose(in);
        return fail("compressing the app failed");
    }

    std::string aset = "ASET";
    put_le32(aset, 0);
    uint64_t at = 56;
    put_le64(aset, at);
    put_le64(aset, icon.size());
    at += icon.size();
    put_le64(aset, at);
    put_le64(aset, nacp.size());
    at += nacp.size();
    put_le64(aset, at);
    put_le64(aset, romfs_size);

    vfs::mkdirs(vfs::dirname(out_vpath));
    std::string tmp = out_vpath + ".part";
    FILE* out = fopen(vfs::real(tmp).c_str(), "wb");
    if (!out) {
        fclose(in);
        return fail("cannot write " + tmp);
    }
    std::vector<char> buf(1u << 20);
    auto copy = [&](uint64_t from, uint64_t n) {
        if (fseek(in, (long)from, SEEK_SET) != 0) return false;
        while (n > 0) {
            size_t k = (size_t)std::min<uint64_t>(n, buf.size());
            if (fread(buf.data(), 1, k, in) != k || fwrite(buf.data(), 1, k, out) != k) return false;
            n -= k;
        }
        return true;
    };
    auto put = [&](const std::string& s) { return s.empty() || fwrite(s.data(), 1, s.size(), out) == s.size(); };
    uint64_t payload_at = (uint64_t)nro_size + aset.size() + icon.size() + nacp.size() + romfs_size;
    std::string tail(kMagic, 8);
    put_le64(tail, payload_at);
    put_le64(tail, payload.size());
    bool ok = copy(0, nro_size) && put(aset) && put(icon) && put(nacp) && copy(nro_size + romfs_off, romfs_size) && put(payload) && put(tail);
    fclose(in);
    ok = fclose(out) == 0 && ok;
    if (!ok) {
        vfs::remove_file(tmp);
        return fail("writing " + out_vpath + " failed (is the SD card full?)");
    }
    if (vfs::exists(out_vpath)) vfs::remove_file(out_vpath);
    return vfs::rename(tmp, out_vpath, err);
}

bool carries_app(const std::string& nro_vpath) {
    FILE* f = fopen(vfs::real(nro_vpath).c_str(), "rb");
    if (!f) return false;
    char tail[8];
    bool ok = fseek(f, -24, SEEK_END) == 0 && fread(tail, 1, 8, f) == 8 && memcmp(tail, kMagic, 8) == 0;
    fclose(f);
    return ok;
}

bool launch(const std::string& nro_vpath, std::string* err) {
    // An app built here comes back to OpenCodeNX when it quits.
    std::string args;
    std::string self = updater::self_path();
    if (carries_app(nro_vpath) && !self.empty())
        args = "--return " + (self.find(' ') == std::string::npos ? self : "\"" + self + "\"");
    return platform::launch_nro(nro_vpath, args, err);
}

bool bundled(const std::string& nro_vpath, Info& info, Files& files) {
    FILE* f = fopen(vfs::real(nro_vpath).c_str(), "rb");
    if (!f) return false;
    std::string tail(24, '\0'), payload;
    bool ok = fseek(f, -24, SEEK_END) == 0 && fread(&tail[0], 1, 24, f) == 24 && memcmp(tail.data(), kMagic, 8) == 0;
    if (ok) {
        uint64_t at = le64(tail, 8), n = le64(tail, 16);
        ok = n < (64u << 20) && fseek(f, (long)at, SEEK_SET) == 0;
        if (ok) {
            payload.resize(n);
            ok = fread(&payload[0], 1, n, f) == n;
        }
    }
    fclose(f);
    std::string pack;
    if (!ok || !zip::gunzip(payload, pack)) return false;
    files.clear();
    size_t p = 0;
    auto need = [&](size_t k) { return p + k <= pack.size(); };
    if (!need(4)) return false;
    uint32_t count = le32(pack, p);
    p += 4;
    for (uint32_t i = 0; i < count; i++) {
        if (!need(4)) return false;
        uint32_t nl = le32(pack, p);
        p += 4;
        if (!need(nl + 4)) return false;
        std::string name = pack.substr(p, nl);
        p += nl;
        uint32_t dl = le32(pack, p);
        p += 4;
        if (!need(dl)) return false;
        files[name] = pack.substr(p, dl);
        p += dl;
    }
    info = Info();
    auto meta = files.find("app.json");
    Json j = meta == files.end() ? Json::object() : Json::parse_or(meta->second, Json::object());
    info.name = j["name"].str("App");
    info.author = j["author"].str(info.author);
    info.version = j["version"].str(info.version);
    info.description = j["description"].str();
    info.main = j["main"].str(files.count("main.js") && !files.count("main.lua") ? "main.js" : "main.lua");
    std::string id = j["id"].str();
    if (id.empty())
        for (char c : to_lower(info.name))
            if (isalnum((unsigned char)c)) id += c;
    info.id = id.empty() ? "app" : id;
    return files.count(info.main) > 0;
}

}  // namespace oc::miniapp
