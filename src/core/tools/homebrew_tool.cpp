// homebrew_tool.cpp: the `homebrew` tool: every .nro on the SD card (list,
// info, launch, delete), and apps the agent writes in Lua or JavaScript (new,
// run, build; the runtime is src/core/miniapp.hpp).
#include <algorithm>

#include "../../platform/platform.hpp"
#include "../engine.hpp"
#include "../miniapp.hpp"
#include "../updater.hpp"
#include "../util.hpp"
#include "../vfs.hpp"
#include "tool.hpp"
#include "tools_internal.hpp"

namespace oc {

namespace {

const char* kApi =
    "The app's main script (main.lua or main.js) defines init(), update(dt) and draw(), all optional; draw() starts on a "
    "cleared 1280x720 screen each frame (60 a second). In Lua and JavaScript alike: "
    "gfx.clear(color), gfx.rect(x, y, w, h, color), gfx.frame(x, y, w, h, color, thickness), gfx.line(x1, y1, x2, y2, color, "
    "thickness), gfx.circle(x, y, r, color, filled), gfx.text(x, y, text, size, color, mono) (returns the x after it), "
    "gfx.measure(text, size, mono) (Lua: w, h; JS: {w, h}), gfx.image(\"file.png\", x, y, w, h, alpha), gfx.imagesize(file), "
    "gfx.clip(x, y, w, h), gfx.unclip(), gfx.width, gfx.height; colours are 0xRRGGBB, 0xAARRGGBB or \"#rrggbb\". "
    "input.down(button) (pressed this frame), input.held(button), input.up(button), input.stick(\"left\"|\"right\") (x, y from "
    "-1 to 1, up is +y), input.touch() (Lua: touching, x, y), input.tap() (where a tap ended this frame, or nothing); buttons: "
    "a b x y l r zl zr plus minus left right up down lstick rstick. The ui kit lays widgets out in a column (the D-pad moves "
    "between them, A or a tap activates): ui.panel(x, y, w), ui.title(text), ui.text(text, color), ui.button(label) (true when "
    "pressed), ui.toggle(label, value), ui.slider(label, value, min, max, step), ui.choice(label, options, index) (index from 1 "
    "in Lua, from 0 in JS), ui.input(label, value) (opens the keyboard), ui.space(px), ui.separator(); each returns the new "
    "value. storage.get(key, default), storage.set(key, value) (any JSON value, kept across runs), storage.keys(); "
    "http.get(url), http.post(url, body, content_type) (Lua: body, status or nil, error; JS: {status, body, ok, error}); "
    "json.encode/json.decode in Lua; app.quit(), app.time() (seconds since start), app.now() (Unix time), app.frame(), "
    "app.name; print() and console.log() go to the log; require(\"name\") loads name.lua or name.js from the app. Lua has "
    "string, table, math, utf8, coroutine and os.time/date/clock. Images are PNG files in the app's folder. + and - pressed "
    "together leave the app.";

std::string base_nro(const Json& in, const ToolContext& ctx) {
    if (in["base"].is_string() && !in["base"].str().empty()) return resolve_path(ctx, in["base"].str());
    std::string self = updater::self_path();
    if (ends_with(to_lower(self), ".nro") && vfs::is_file(self) && !miniapp::carries_app(self)) return self;
    for (const char* p : {"/switch/OpenCodeNX/OpenCodeNX.nro", "/switch/OpenCodeNX.nro"})
        if (vfs::is_file(p)) return p;
    return "";
}

// Apps are looked for in /switch; tests point this elsewhere.
std::string g_root = "/switch";

class HomebrewTool : public Tool {
public:
    std::string name() const override { return "homebrew"; }
    std::string description() const override {
        return std::string(
                   "Homebrew apps on the console: every .nro on the SD card, and new ones written in Lua or JavaScript. "
                   "Actions: list (every .nro with its name, author, version and path; search filters; apps made here say "
                   "where their sources are); info (app: name, author, version, size and its icon as a picture); launch (app: "
                   "OpenCodeNX closes and the app opens; an app made here comes back to OpenCodeNX when it quits; launch when "
                   "the user asks); delete (app; delete_folder true also removes its folder, sources included). Making one: "
                   "new (name, lang lua or js) makes /switch/<id>/source/ with app.json and a working main script, then write "
                   "the code there with the file tools; run (app; frames, default 60; input steps; keyboard answers) runs it "
                   "without a screen and returns a picture of the last frame, the ui kit's widgets as text, the log and any "
                   "error; build (app) writes /switch/<id>/<id>.nro with the app's name, author, version and icon (icon.png or "
                   "icon.jpg in source/, else one drawn from its name): a homebrew app like any other, in the homebrew menu "
                   "and in OpenCodeNX's + > Homebrew. Build again after each change. app is an .nro path, or for apps made "
                   "here their id, name or source folder. app.json: {\"name\", \"author\", \"version\", \"description\", "
                   "\"main\"}. Input steps for run: {\"frame\": 10, \"press\": [\"a\"]}, {\"frame\": 20, \"hold\": [\"right\"], "
                   "\"frames\": 30}, {\"frame\": 50, \"tap\": [640, 360]}, {\"frame\": 60, \"stick\": \"left\", \"x\": 1, \"y\": 0, "
                   "\"frames\": 10}. ") +
               kApi;
    }
    Json schema() const override {
        Json step = Json::object();
        step["type"] = "object";
        step["description"] = "An input step: frame, and press, hold (with frames), tap [x, y] or stick (with x, y, frames)";
        return schema_object({{"action", schema_enum("What to do", {"list", "info", "launch", "delete", "new", "run", "build"})},
                              {"app", schema_string("The app: an .nro path, or for apps made here their id, name or source folder")},
                              {"path", schema_string("The .nro path (the same as app)")},
                              {"search", schema_string("list: filter by name, author or path")},
                              {"args", schema_string("launch: arguments for the app")},
                              {"delete_folder", schema_bool("delete: also delete the app's folder")},
                              {"name", schema_string("new: the app's name")},
                              {"lang", schema_enum("new: the language (default lua)", {"lua", "js"})},
                              {"frames", schema_number("run: frames to run at 60 a second (default 60, max 3600)")},
                              {"input", schema_array("run: input steps", step)},
                              {"keyboard", schema_array("run: what the keyboard answers to ui.input, in order", schema_string("Text"))},
                              {"save", schema_bool("run: keep what the app stores (default false: a trial run)")},
                              {"base", schema_string("build: OpenCodeNX's .nro to build from (found by itself)")}},
                             {"action"});
    }
    std::string title(const Json& in) const override {
        std::string a = in["action"].str("list");
        std::string what = a == "new" ? in["name"].str() : a == "list" ? in["search"].str() : app_arg(in);
        return a + (what.empty() ? "" : " " + what);
    }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext& ctx) const override {
        std::string a = in["action"].str();
        PermissionNeed n;
        if (a == "launch" || a == "delete") {
            std::string path = nro_of(in, ctx);
            if (path.empty()) return {};
            n.action = a == "launch" ? "launch" : "uninstall";
            n.resources = {path};
            n.title = a == "launch" ? "Launch " + path + " (OpenCodeNX will close)"
                                    : "Delete " + (in["delete_folder"].boolean(false) ? vfs::dirname(path) + "/" : path);
            n.always = {path};
            return {n};
        }
        n.action = "edit";
        if (a == "new") {
            std::string dir = vfs::join(vfs::join(g_root, miniapp::new_id(g_root, in["name"].str())), "source");
            n.resources = {dir};
            n.title = "Make the app " + in["name"].str() + " in " + dir;
            n.always = {vfs::dirname(dir) + "/*"};
        } else if (a == "build") {
            miniapp::Info info;
            if (!miniapp::find(g_root, ctx.cwd, app_arg(in), info, nullptr)) return {};
            n.resources = {info.nro};
            n.title = "Build " + info.name + " as " + info.nro;
            n.always = {vfs::dirname(info.nro) + "/*"};
        } else {
            return {};
        }
        return {n};
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string a = in["action"].str("list");
        ToolResult r;
        r.title = title(in);
        std::string err;
        if (a == "list") return list(in);
        if (a == "new") {
            miniapp::Info info;
            if (!miniapp::create(g_root, in["name"].str(), in["lang"].str("lua"), info, &err)) return ToolResult::fail(err);
            r.output = "Made " + info.dir + " with app.json and " + info.main + " (a counter to start from). Write the app's code "
                       "there, try it with {\"action\": \"run\", \"app\": \"" + info.id + "\"}, then build it with {\"action\": "
                       "\"build\", \"app\": \"" + info.id + "\"} (it becomes " + info.nro + ").";
            r.metadata["dir"] = info.dir;
            r.metadata["nro"] = info.nro;
            return r;
        }
        if (a == "run" || a == "build") {
            miniapp::Info info;
            if (!miniapp::find(g_root, ctx.cwd, app_arg(in), info, &err)) return ToolResult::fail(err);
            if (a == "run") return run(info, in, ctx);
            std::string base = base_nro(in, ctx);
            if (base.empty())
                return ToolResult::fail("OpenCodeNX's own .nro is needed to build from; pass its path as base "
                                        "(it is usually /switch/OpenCodeNX/OpenCodeNX.nro)");
            miniapp::Files files;
            if (!miniapp::load_files(info.dir, files, &err)) return ToolResult::fail(err);
            if (ctx.snapshot) ctx.snapshot(info.nro);
            if (!miniapp::build_nro(base, info, files, info.nro, &err)) return ToolResult::fail(err);
            vfs::written(info.nro);
            r.output = "Built " + info.name + " " + info.version + " as " + info.nro + " (" + human_bytes(vfs::stat(info.nro).size) +
                       "). It is in the homebrew menu and in + > Homebrew now; launch starts it.";
            r.metadata["path"] = info.nro;
            return r;
        }
        std::string path = nro_of(in, ctx, &err);
        if (path.empty()) return ToolResult::fail(err.empty() ? "app is required (an .nro path, or an app made here)" : err);
        if (!vfs::is_file(path)) return ToolResult::fail("No such file: " + path);
        if (a == "info") {
            NroInfo info;
            std::string icon;
            if (!read_nro_info(path, info, &icon)) return ToolResult::fail(path + " is not an .nro");
            r.title = info.name;
            r.output = "Name: " + info.name + "\nAuthor: " + info.author + "\nVersion: " + info.version + "\nSize: " + human_bytes(info.size) +
                       "\nPath: " + path + "\n";
            std::string src = nro_source_dir(path);
            if (!src.empty()) r.output += "Sources: " + src + " (made here)\n";
            if (icon.size() > 2 && (unsigned char)icon[0] == 0xFF && (unsigned char)icon[1] == 0xD8)
                r.images.push_back({"image/jpeg", base64_encode(icon)});
            return r;
        }
        if (a == "launch") {
            bool ok = in["args"].str().empty() ? miniapp::launch(path, &err) : platform::launch_nro(path, in["args"].str(), &err);
            if (!ok) return ToolResult::fail("Cannot launch: " + err);
            if (ctx.engine) ctx.engine->closing_for("to open " + path + ", as you asked with the homebrew tool");
            r.output = platform::is_switch() ? "Launching " + path + ". OpenCodeNX closes now, and you carry on in the background in a moment: "
                                               "look at the screen to see the app, which waits for its own buttons." : "Launch simulated (host build): " + path;
            return r;
        }
        if (a == "delete") {
            std::string target = in["delete_folder"].boolean(false) ? vfs::dirname(path) : path;
            if (target == "/switch" || target == "/" || target == "/switch/OpenCodeNX")
                return ToolResult::fail(target + " stays: it holds other apps or OpenCodeNX itself");
            if (ctx.snapshot) ctx.snapshot(target);
            bool ok = vfs::is_dir(target) ? vfs::remove_tree(target, &err) : vfs::remove_file(target, &err);
            if (!ok) return ToolResult::fail("Cannot delete " + target + ": " + err);
            r.output = "Deleted " + target + " (/undo restores it).";
            return r;
        }
        return ToolResult::fail("unknown action \"" + a + "\" (list, info, launch, delete, new, run, build)");
    }

private:
    static std::string app_arg(const Json& in) { return in["app"].str().empty() ? in["path"].str() : in["app"].str(); }

    // The .nro an action is about: a path, or an app made here.
    static std::string nro_of(const Json& in, const ToolContext& ctx, std::string* err = nullptr) {
        std::string what = trim(app_arg(in));
        if (what.empty()) return "";
        if (what.find('/') != std::string::npos || ends_with(to_lower(what), ".nro")) {
            std::string p = resolve_path(ctx, what);
            if (vfs::extension(p) == ".nro" || !vfs::is_dir(p)) return p;
        }
        miniapp::Info info;
        if (miniapp::find(g_root, ctx.cwd, what, info, nullptr)) return info.nro;
        for (const auto& p : find_nros()) {   // a name from list
            NroInfo ni;
            if (read_nro_info(p, ni) && to_lower(ni.name) == to_lower(what)) return p;
        }
        if (err) *err = "no homebrew app called \"" + what + "\" (list shows them)";
        return "";
    }

    static ToolResult list(const Json& in) {
        std::string q = in["search"].str();
        std::string out;
        size_t n = 0;
        Json arr = Json::array();
        for (const auto& p : find_nros()) {
            NroInfo info;
            if (!read_nro_info(p, info)) continue;
            if (!q.empty() && !icontains(info.name, q) && !icontains(p, q) && !icontains(info.author, q)) continue;
            std::string src = nro_source_dir(p);
            out += info.name + (info.version.empty() ? "" : " v" + info.version) + (info.author.empty() ? "" : " by " + info.author) +
                   " — " + p + " (" + human_bytes(info.size) + ")" + (src.empty() ? "" : ", made here: sources in " + src) + "\n";
            Json j = Json::object();
            j["name"] = info.name;
            j["version"] = info.version;
            j["author"] = info.author;
            j["path"] = p;
            if (!src.empty()) j["source"] = src;
            arr.push_back(j);
            n++;
        }
        // Apps made here that were never built.
        for (const auto& i : miniapp::list(g_root)) {
            if (vfs::is_file(i.nro) || (!q.empty() && !icontains(i.name, q) && !icontains(i.dir, q))) continue;
            out += i.name + " v" + i.version + " — not built yet: sources in " + i.dir + " (build makes " + i.nro + ")\n";
            n++;
        }
        ToolResult r;
        r.title = std::to_string(n) + " apps";
        r.output = out.empty() ? "No homebrew found in /switch" : out;
        r.metadata["apps"] = arr;
        return r;
    }

    static ToolResult run(const miniapp::Info& info, const Json& in, ToolContext& ctx) {
        miniapp::Files files;
        std::string err;
        if (!miniapp::load_files(info.dir, files, &err)) return ToolResult::fail(err);
        auto fonts = miniapp::make_fonts();
        miniapp::Runtime rt(*fonts);
        rt.save_storage = in["save"].boolean(false);
        std::vector<std::string> answers;
        for (const auto& k : in["keyboard"].elements()) answers.push_back(k.str());
        size_t next_answer = 0;
        int asked = 0;
        rt.keyboard = [&](const std::string&, const std::string&, std::string& out) {
            asked++;
            if (next_answer >= answers.size()) return false;
            out = answers[next_answer++];
            return true;
        };
        std::vector<std::string> allowed;
        rt.net_check = [&](const std::string& method, const std::string& url, std::string* why) {
            std::string host = url.substr(0, url.find('/', url.find("://") + 3));
            if (std::find(allowed.begin(), allowed.end(), host) != allowed.end() || !ctx.ask) return true;
            PermissionNeed n;
            n.action = method == "GET" ? "webfetch" : "webfetch_post";
            n.resources = {url};
            n.title = info.name + ": " + method + " " + url;
            n.always = {host + "/*"};
            if (!ctx.ask(n, why)) return false;
            allowed.push_back(host);
            return true;
        };
        ToolResult r;
        r.title = "run " + info.name;
        bool started = rt.start(info, std::move(files), info.storage(), &err);
        int frames = (int)std::clamp<int64_t>(in["frames"].integer(60), 1, 3600);
        // Input steps, per frame.
        struct Step { int frame = 0, frames = 1; uint32_t buttons = 0; bool tap = false; int x = 0, y = 0; int stick = -1; float sx = 0, sy = 0; };
        std::vector<Step> steps;
        for (const auto& s : in["input"].elements()) {
            Step st;
            st.frame = (int)s["frame"].integer(0);
            auto names = [&](const Json& v) {
                uint32_t b = 0;
                if (v.is_string()) b |= miniapp::button_bit(v.str());
                for (const auto& e : v.elements()) b |= miniapp::button_bit(e.str());
                return b;
            };
            if (s.has("press")) st.buttons = names(s["press"]);
            if (s.has("hold")) {
                st.buttons = names(s["hold"]);
                st.frames = (int)std::max<int64_t>(1, s["frames"].integer(30));
            }
            if (s["tap"].is_array() && s["tap"].size() >= 2) {
                st.tap = true;
                st.x = (int)s["tap"][0].integer();
                st.y = (int)s["tap"][1].integer();
            }
            if (s.has("stick")) {
                st.stick = to_lower(s["stick"].str("left")) == "right" ? 1 : 0;
                st.sx = (float)std::clamp(s["x"].number(0), -1.0, 1.0);
                st.sy = (float)std::clamp(s["y"].number(0), -1.0, 1.0);
                st.frames = (int)std::max<int64_t>(1, s["frames"].integer(30));
            }
            steps.push_back(st);
        }
        int ran = 0;
        if (started) {
            for (int f = 0; f < frames && !rt.quit_requested() && rt.error().empty(); f++) {
                if (ctx.cancelled()) break;
                miniapp::Pad pad;
                for (const auto& st : steps) {
                    bool on = f >= st.frame && f < st.frame + st.frames;
                    if (on) pad.held |= st.buttons;
                    if (st.tap && f == st.frame) {
                        pad.touching = true;
                        pad.tx = st.x;
                        pad.ty = st.y;
                    }
                    if (on && st.stick == 0) { pad.lx = st.sx; pad.ly = st.sy; }
                    if (on && st.stick == 1) { pad.rx = st.sx; pad.ry = st.sy; }
                }
                rt.frame(pad, 1.0 / 60);
                ran++;
            }
        } else {
            rt.frame(miniapp::Pad(), 1.0 / 60);   // the error screen
        }
        rt.stop();
        std::string out = info.name + " (" + info.lang() + ") ran " + std::to_string(ran) + " frame" + (ran == 1 ? "" : "s");
        if (rt.quit_requested()) out += " and quit (app.quit)";
        out += ".\n";
        std::string ui = rt.ui_text();
        if (!ui.empty()) out += "\nWidgets on the screen (> is the focused one):\n" + ui + "\n";
        std::string log = rt.take_log();
        if (!log.empty()) out += "\nLog:\n" + truncate_output(log, 20000, 300, "") ;
        if (asked > (int)answers.size()) out += "\nui.input opened the keyboard " + std::to_string(asked) + " times; pass answers in keyboard.\n";
        if (!rt.error().empty()) {
            out += "\nError: " + rt.error() + "\n";
            r.error = true;
        }
        if (!rt.save_storage) out += "\n(A trial run: storage was read but kept as it was; save: true keeps changes.)\n";
        r.output = out;
        std::string png = img::png_encode(rt.screen().image());
        if (!png.empty()) r.images.push_back({"image/png", base64_encode(png)});
        r.metadata["frames"] = ran;
        return r;
    }
};

}  // namespace

void register_homebrew_tool(ToolRegistry& reg) { reg.add(std::make_unique<HomebrewTool>()); }

void set_homebrew_root(const std::string& root) { g_root = root; }

}  // namespace oc
