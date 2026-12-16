// miniapp_tool.cpp: the `miniapp` tool: makes, tries, opens and exports
// the mini-apps of src/core/miniapp.hpp.
#include <algorithm>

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

std::string data_dir(const ToolContext& ctx) { return ctx.engine ? ctx.engine->data_dir() : "/switch/OpenCodeNX"; }

std::string base_nro(const Json& in, const ToolContext& ctx) {
    if (in["base"].is_string() && !in["base"].str().empty()) return resolve_path(ctx, in["base"].str());
    std::string self = updater::self_path();
    if (ends_with(to_lower(self), ".nro") && vfs::is_file(self)) return self;
    for (const char* p : {"/switch/OpenCodeNX/OpenCodeNX.nro", "/switch/OpenCodeNX.nro"})
        if (vfs::is_file(p)) return p;
    return "";
}

std::string out_path(const Json& in, const ToolContext& ctx, const miniapp::Info& info) {
    if (in["path"].is_string() && !in["path"].str().empty()) {
        std::string p = resolve_path(ctx, in["path"].str());
        return ends_with(to_lower(p), ".nro") ? p : vfs::join(p, info.id + ".nro");
    }
    return "/switch/" + info.id + ".nro";
}

class MiniappTool : public Tool {
public:
    std::string name() const override { return "miniapp"; }
    std::string description() const override {
        return std::string(
                   "Makes small apps for the console in Lua or JavaScript, runs them to see their screen, opens them full screen "
                   "for the user, and exports them as homebrew .nro files of their own that show up in the homebrew menu. "
                   "Actions: list; new (name, lang lua or js: makes <data>/apps/<id>/ with app.json and a working main script, "
                   "then write the code with the file tools); run (app; frames, default 60; input steps; keyboard answers): runs "
                   "it without a screen and returns a picture of the last frame, the ui kit's widgets as text, the log and any "
                   "error; open (app): full screen on the console; export (app; path, default /switch/<id>.nro): the .nro with "
                   "the app's name, author, version and icon (icon.png or icon.jpg in its folder, else one drawn from its name); "
                   "remove (app). app is the app's id, its name or its folder. app.json: {\"name\", \"author\", \"version\", "
                   "\"description\", \"main\"}. Input steps for run: {\"frame\": 10, \"press\": [\"a\"]}, {\"frame\": 20, \"hold\": "
                   "[\"right\"], \"frames\": 30}, {\"frame\": 50, \"tap\": [640, 360]}, {\"frame\": 60, \"stick\": \"left\", \"x\": 1, "
                   "\"y\": 0, \"frames\": 10}. ") +
               kApi;
    }
    Json schema() const override {
        Json step = Json::object();
        step["type"] = "object";
        step["description"] = "An input step: frame, and press, hold (with frames), tap [x, y] or stick (with x, y, frames)";
        return schema_object({{"action", schema_enum("What to do", {"list", "new", "run", "open", "export", "remove"})},
                              {"app", schema_string("The app: its id, its name or its folder")},
                              {"name", schema_string("new: the app's name")},
                              {"lang", schema_enum("new: the language (default lua)", {"lua", "js"})},
                              {"frames", schema_number("run: frames to run at 60 a second (default 60, max 3600)")},
                              {"input", schema_array("run: input steps", step)},
                              {"keyboard", schema_array("run: what the keyboard answers to ui.input, in order", schema_string("Text"))},
                              {"save", schema_bool("run: keep what the app stores (default false: a trial run)")},
                              {"path", schema_string("export: where the .nro goes (default /switch/<id>.nro)")},
                              {"base", schema_string("export: OpenCodeNX's .nro to build from (found by itself)")}},
                             {"action"});
    }
    std::string title(const Json& in) const override {
        std::string a = in["action"].str();
        if (a == "new") return "miniapp: new " + in["name"].str();
        if (a == "list") return "miniapp: list";
        return "miniapp: " + a + " " + in["app"].str();
    }
    std::vector<PermissionNeed> permissions(const Json& in, const ToolContext& ctx) const override {
        std::string a = in["action"].str();
        PermissionNeed n;
        n.action = "edit";
        if (a == "new") {
            n.resources = {miniapp::apps_dir(data_dir(ctx))};
            n.title = "Make the mini-app " + in["name"].str() + " in " + n.resources[0];
        } else if (a == "export" || a == "remove") {
            miniapp::Info info;
            if (!miniapp::find(data_dir(ctx), ctx.cwd, in["app"].str(), info, nullptr)) return {};
            n.resources = {a == "export" ? out_path(in, ctx, info) : info.dir};
            n.title = a == "export" ? "Export " + info.name + " as " + n.resources[0] : "Delete the mini-app " + info.name + " (" + info.dir + ")";
            if (a == "remove") return {n};
        } else {
            return {};
        }
        n.always = {n.resources[0] + "*"};
        return {n};
    }

    ToolResult execute(const Json& in, ToolContext& ctx) override {
        std::string a = in["action"].str();
        std::string data = data_dir(ctx);
        ToolResult r;
        r.title = title(in);
        if (a == "list") {
            auto apps = miniapp::list(data);
            if (apps.empty()) r.output = "No mini-apps yet in " + miniapp::apps_dir(data) + " (action new makes one).";
            for (const auto& i : apps)
                r.output += i.id + "  " + i.name + " " + i.version + " (" + i.lang() + ", " + i.dir + ")" +
                            (i.description.empty() ? "" : ": " + i.description) + "\n";
            return r;
        }
        if (a == "new") {
            miniapp::Info info;
            std::string err;
            if (!miniapp::create(data, in["name"].str(), in["lang"].str("lua"), info, &err)) return ToolResult::fail(err);
            r.output = "Made " + info.dir + " with app.json and " + info.main + " (a counter to start from). Write the app's code "
                       "there, then run it with {\"action\": \"run\", \"app\": \"" + info.id + "\"}.";
            r.metadata["dir"] = info.dir;
            return r;
        }
        miniapp::Info info;
        std::string err;
        if (!miniapp::find(data, ctx.cwd, in["app"].str(), info, &err)) return ToolResult::fail(err);
        if (a == "run") return run(info, in, ctx);
        if (a == "open") {
            if (!miniapp::open(info.dir, &err)) return ToolResult::fail(err);
            r.output = info.name + " is open on the console's screen (+ and - together go back).";
            return r;
        }
        if (a == "export") {
            std::string base = base_nro(in, ctx);
            if (base.empty())
                return ToolResult::fail("OpenCodeNX's own .nro is needed to build from; pass its path as base "
                                        "(it is usually /switch/OpenCodeNX/OpenCodeNX.nro)");
            miniapp::Files files;
            if (!miniapp::load_files(info.dir, files, &err)) return ToolResult::fail(err);
            std::string out = out_path(in, ctx, info);
            if (ctx.snapshot) ctx.snapshot(out);
            if (!miniapp::export_nro(base, info, files, out, &err)) return ToolResult::fail(err);
            vfs::written(out);
            r.output = "Exported " + info.name + " " + info.version + " to " + out + " (" + human_bytes(vfs::stat(out).size) +
                       "). It is in the homebrew menu now, as an app of its own.";
            r.metadata["path"] = out;
            return r;
        }
        if (a == "remove") {
            if (!vfs::remove_tree(info.dir, &err)) return ToolResult::fail(err);
            r.output = "Deleted " + info.dir + ".";
            return r;
        }
        return ToolResult::fail("unknown action \"" + a + "\" (list, new, run, open, export, remove)");
    }

private:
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
        r.title = "miniapp: run " + info.name;
        bool started = rt.start(info, std::move(files), vfs::join(info.dir, "storage.json"), &err);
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

void register_miniapp_tool(ToolRegistry& reg) { reg.add(std::make_unique<MiniappTool>()); }

}  // namespace oc
