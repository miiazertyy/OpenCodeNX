// miniapp_js.cpp: the agent's homebrew apps in JavaScript, on QuickJS. The same API as in
// Lua (miniapp_lua.cpp), shaped for JavaScript: several results come back
// as objects, ui.choice counts from 0, JSON is the language's own.
#include <cmath>
#include <cstring>

#include "../third_party/quickjs/quickjs.h"
#include "miniapp_impl.hpp"
#include "util.hpp"

namespace oc::miniapp {

namespace {

constexpr uint32_t kDefaultText = 0xFFEEEEEE;

struct JsScript : Script {
    Runtime::Impl& I;
    JSRuntime* rt = nullptr;
    JSContext* ctx = nullptr;
    JSValue modules = JS_UNDEFINED;
    explicit JsScript(Runtime::Impl& i) : I(i) {}
    ~JsScript() override {
        if (ctx) {
            JS_FreeValue(ctx, modules);
            JS_FreeContext(ctx);
        }
        if (rt) JS_FreeRuntime(rt);
    }
    bool open();
    bool run_main(const std::string& name, const std::string& src, std::string& err) override;
    bool call(const char* fn, double dt, std::string& err) override;
    bool settle(std::string& err);
};

JsScript& script(JSContext* ctx) { return *(JsScript*)JS_GetContextOpaque(ctx); }
Runtime::Impl& impl(JSContext* ctx) { return script(ctx).I; }

int interrupt(JSRuntime*, void* opaque) { return ((JsScript*)opaque)->I.out_of_time() ? 1 : 0; }

std::string str(JSContext* ctx, JSValueConst v) {
    size_t n = 0;
    const char* s = JS_ToCStringLen(ctx, &n, v);
    if (!s) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return "";
    }
    std::string r(s, n);
    JS_FreeCString(ctx, s);
    return r;
}

std::string error_text(JSContext* ctx) {
    JSValue e = JS_GetException(ctx);
    std::string s = str(ctx, e);
    if (JS_IsObject(e)) {
        JSValue st = JS_GetPropertyStr(ctx, e, "stack");
        if (JS_IsString(st)) {
            auto lines = split_lines(str(ctx, st));
            if (lines.size() > 4) lines.resize(4);
            for (const auto& l : lines)
                if (!trim(l).empty()) s += "\n" + l;
        }
        JS_FreeValue(ctx, st);
    }
    JS_FreeValue(ctx, e);
    if (contains(s, "interrupted")) s = "the script ran for too long (an endless loop?)";
    return s;
}

bool has(int argc, JSValueConst* argv, int i) { return i < argc && !JS_IsUndefined(argv[i]) && !JS_IsNull(argv[i]); }

bool num(JSContext* ctx, int argc, JSValueConst* argv, int i, double& out) {
    if (i >= argc) {
        JS_ThrowTypeError(ctx, "argument %d is missing", i + 1);
        return false;
    }
    return JS_ToFloat64(ctx, &out, argv[i]) == 0;
}
bool inum(JSContext* ctx, int argc, JSValueConst* argv, int i, int& out) {
    double d;
    if (!num(ctx, argc, argv, i, d)) return false;
    out = std::isfinite(d) ? (int)std::floor(std::clamp(d, -1e9, 1e9)) : 0;
    return true;
}
int oint(JSContext* ctx, int argc, JSValueConst* argv, int i, int def) {
    int v = def;
    if (has(argc, argv, i) && !inum(ctx, argc, argv, i, v)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return def;
    }
    return v;
}

bool color(JSContext* ctx, int argc, JSValueConst* argv, int i, uint32_t def, uint32_t& out) {
    out = def;
    if (!has(argc, argv, i)) return true;
    if (JS_IsNumber(argv[i])) {
        int64_t v = 0;
        JS_ToInt64(ctx, &v, argv[i]);
        out = color_from_number(v);
        return true;
    }
    if (JS_IsString(argv[i]) && color_from_string(str(ctx, argv[i]), out)) return true;
    JS_ThrowTypeError(ctx, "argument %d: a colour (0xRRGGBB, 0xAARRGGBB or \"#rrggbb\")", i + 1);
    return false;
}

bool button(JSContext* ctx, int argc, JSValueConst* argv, uint32_t& out) {
    out = argc > 0 ? button_bit(str(ctx, argv[0])) : 0;
    if (out) return true;
    JS_ThrowTypeError(ctx, "a button: a b x y l r zl zr plus minus left right up down lstick rstick");
    return false;
}

std::string text_arg(JSContext* ctx, int argc, JSValueConst* argv, int i) { return i < argc ? str(ctx, argv[i]) : ""; }

JSValue obj2(JSContext* ctx, const char* a, JSValue va, const char* b, JSValue vb) {
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, a, va);
    JS_SetPropertyStr(ctx, o, b, vb);
    return o;
}

#define FN(name) JSValue name(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv)
#define UNUSED_ARGS (void)argc, (void)argv

// ── gfx ──

FN(g_clear) {
    uint32_t c;
    if (!color(ctx, argc, argv, 0, 0xFF0A0A0A, c)) return JS_EXCEPTION;
    impl(ctx).screen().clear(c);
    return JS_UNDEFINED;
}
FN(g_rect) {
    int x, y, w, h;
    uint32_t c;
    if (!inum(ctx, argc, argv, 0, x) || !inum(ctx, argc, argv, 1, y) || !inum(ctx, argc, argv, 2, w) ||
        !inum(ctx, argc, argv, 3, h) || !color(ctx, argc, argv, 4, kDefaultText, c))
        return JS_EXCEPTION;
    impl(ctx).screen().fill(x, y, w, h, c);
    return JS_UNDEFINED;
}
FN(g_frame) {
    int x, y, w, h;
    uint32_t c;
    if (!inum(ctx, argc, argv, 0, x) || !inum(ctx, argc, argv, 1, y) || !inum(ctx, argc, argv, 2, w) ||
        !inum(ctx, argc, argv, 3, h) || !color(ctx, argc, argv, 4, kDefaultText, c))
        return JS_EXCEPTION;
    impl(ctx).screen().frame(x, y, w, h, c, oint(ctx, argc, argv, 5, 1));
    return JS_UNDEFINED;
}
FN(g_line) {
    int x0, y0, x1, y1;
    uint32_t c;
    if (!inum(ctx, argc, argv, 0, x0) || !inum(ctx, argc, argv, 1, y0) || !inum(ctx, argc, argv, 2, x1) ||
        !inum(ctx, argc, argv, 3, y1) || !color(ctx, argc, argv, 4, kDefaultText, c))
        return JS_EXCEPTION;
    impl(ctx).screen().line(x0, y0, x1, y1, c, oint(ctx, argc, argv, 5, 1));
    return JS_UNDEFINED;
}
FN(g_circle) {
    int x, y, r;
    uint32_t c;
    if (!inum(ctx, argc, argv, 0, x) || !inum(ctx, argc, argv, 1, y) || !inum(ctx, argc, argv, 2, r) ||
        !color(ctx, argc, argv, 3, kDefaultText, c))
        return JS_EXCEPTION;
    bool filled = !has(argc, argv, 4) || JS_ToBool(ctx, argv[4]);
    impl(ctx).screen().circle(x, y, r, c, filled);
    return JS_UNDEFINED;
}
FN(g_text) {
    int x, y;
    uint32_t c;
    if (!inum(ctx, argc, argv, 0, x) || !inum(ctx, argc, argv, 1, y) || !color(ctx, argc, argv, 4, kDefaultText, c))
        return JS_EXCEPTION;
    bool mono = has(argc, argv, 5) && JS_ToBool(ctx, argv[5]);
    int end = impl(ctx).text(x, y, text_arg(ctx, argc, argv, 2), oint(ctx, argc, argv, 3, 24), c, mono, 0);
    return JS_NewInt32(ctx, end);
}
FN(g_measure) {
    std::string s = text_arg(ctx, argc, argv, 0);
    int size = std::clamp(oint(ctx, argc, argv, 1, 24), 6, 400);
    bool mono = has(argc, argv, 2) && JS_ToBool(ctx, argv[2]);
    Runtime::Impl& I = impl(ctx);
    int w = I.measure(s, size, mono);
    int lines = 1 + (int)std::count(s.begin(), s.end(), '\n');
    return obj2(ctx, "w", JS_NewInt32(ctx, w), "h", JS_NewInt32(ctx, lines * I.font(mono).line(size)));
}
FN(g_image) {
    int x, y;
    if (!inum(ctx, argc, argv, 1, x) || !inum(ctx, argc, argv, 2, y)) return JS_EXCEPTION;
    std::string err;
    if (!impl(ctx).image(text_arg(ctx, argc, argv, 0), x, y, oint(ctx, argc, argv, 3, 0), oint(ctx, argc, argv, 4, 0),
                         oint(ctx, argc, argv, 5, 255), err))
        return JS_ThrowTypeError(ctx, "%s", err.c_str());
    return JS_UNDEFINED;
}
FN(g_imagesize) {
    int w = 0, h = 0;
    std::string err;
    if (!impl(ctx).image_size(text_arg(ctx, argc, argv, 0), w, h, err)) return JS_ThrowTypeError(ctx, "%s", err.c_str());
    return obj2(ctx, "w", JS_NewInt32(ctx, w), "h", JS_NewInt32(ctx, h));
}
FN(g_clip) {
    int x, y, w, h;
    if (!inum(ctx, argc, argv, 0, x) || !inum(ctx, argc, argv, 1, y) || !inum(ctx, argc, argv, 2, w) || !inum(ctx, argc, argv, 3, h))
        return JS_EXCEPTION;
    impl(ctx).screen().clip(x, y, w, h);
    return JS_UNDEFINED;
}
FN(g_unclip) {
    UNUSED_ARGS;
    impl(ctx).screen().unclip();
    return JS_UNDEFINED;
}

// ── input ──

FN(i_down) {
    uint32_t b;
    if (!button(ctx, argc, argv, b)) return JS_EXCEPTION;
    return JS_NewBool(ctx, impl(ctx).is_down(b));
}
FN(i_held) {
    uint32_t b;
    if (!button(ctx, argc, argv, b)) return JS_EXCEPTION;
    return JS_NewBool(ctx, impl(ctx).is_held(b));
}
FN(i_up) {
    uint32_t b;
    if (!button(ctx, argc, argv, b)) return JS_EXCEPTION;
    return JS_NewBool(ctx, impl(ctx).is_up(b));
}
FN(i_stick) {
    std::string side = has(argc, argv, 0) ? str(ctx, argv[0]) : "left";
    bool right = !side.empty() && (side[0] == 'r' || side[0] == 'R');
    const Pad& p = impl(ctx).pad;
    return obj2(ctx, "x", JS_NewFloat64(ctx, right ? p.rx : p.lx), "y", JS_NewFloat64(ctx, right ? p.ry : p.ly));
}
FN(i_touch) {
    UNUSED_ARGS;
    const Pad& p = impl(ctx).pad;
    JSValue o = obj2(ctx, "x", JS_NewInt32(ctx, p.tx), "y", JS_NewInt32(ctx, p.ty));
    JS_SetPropertyStr(ctx, o, "touching", JS_NewBool(ctx, p.touching));
    return o;
}
FN(i_tap) {
    UNUSED_ARGS;
    Runtime::Impl& I = impl(ctx);
    if (!I.tap) return JS_NULL;
    return obj2(ctx, "x", JS_NewInt32(ctx, I.tap_x), "y", JS_NewInt32(ctx, I.tap_y));
}

// ── ui ──

FN(u_panel) {
    int x, y;
    if (!inum(ctx, argc, argv, 0, x) || !inum(ctx, argc, argv, 1, y)) return JS_EXCEPTION;
    impl(ctx).ui_panel(x, y, oint(ctx, argc, argv, 2, kWidth - 2 * x));
    return JS_UNDEFINED;
}
FN(u_title) {
    impl(ctx).ui_title(text_arg(ctx, argc, argv, 0));
    return JS_UNDEFINED;
}
FN(u_text) {
    uint32_t c;
    if (!color(ctx, argc, argv, 1, kDefaultText, c)) return JS_EXCEPTION;
    impl(ctx).ui_text(text_arg(ctx, argc, argv, 0), c);
    return JS_UNDEFINED;
}
FN(u_button) { return JS_NewBool(ctx, impl(ctx).ui_button(text_arg(ctx, argc, argv, 0))); }
FN(u_toggle) {
    bool v = argc > 1 && JS_ToBool(ctx, argv[1]);
    return JS_NewBool(ctx, impl(ctx).ui_toggle(text_arg(ctx, argc, argv, 0), v));
}
FN(u_slider) {
    double v = 0, lo = 0, hi = 100, step = 0;
    if (!num(ctx, argc, argv, 1, v)) return JS_EXCEPTION;
    if (has(argc, argv, 2) && !num(ctx, argc, argv, 2, lo)) return JS_EXCEPTION;
    if (has(argc, argv, 3) && !num(ctx, argc, argv, 3, hi)) return JS_EXCEPTION;
    if (has(argc, argv, 4) && !num(ctx, argc, argv, 4, step)) return JS_EXCEPTION;
    return JS_NewFloat64(ctx, impl(ctx).ui_slider(text_arg(ctx, argc, argv, 0), v, lo, hi, step));
}
FN(u_choice) {
    std::vector<std::string> opts;
    if (argc > 1 && JS_IsArray(ctx, argv[1])) {
        JSValue len = JS_GetPropertyStr(ctx, argv[1], "length");
        uint32_t n = 0;
        JS_ToUint32(ctx, &n, len);
        JS_FreeValue(ctx, len);
        for (uint32_t i = 0; i < n && i < 1000; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, argv[1], i);
            opts.push_back(str(ctx, e));
            JS_FreeValue(ctx, e);
        }
    } else {
        return JS_ThrowTypeError(ctx, "ui.choice(label, options, index): options is an array");
    }
    return JS_NewInt32(ctx, impl(ctx).ui_choice(text_arg(ctx, argc, argv, 0), opts, oint(ctx, argc, argv, 2, 0)));
}
FN(u_input) {
    std::string v = has(argc, argv, 1) ? str(ctx, argv[1]) : "";
    std::string r = impl(ctx).ui_input(text_arg(ctx, argc, argv, 0), v);
    return JS_NewStringLen(ctx, r.data(), r.size());
}
FN(u_space) {
    impl(ctx).ui_space(oint(ctx, argc, argv, 0, 16));
    return JS_UNDEFINED;
}
FN(u_separator) {
    UNUSED_ARGS;
    impl(ctx).ui_separator();
    return JS_UNDEFINED;
}

// ── storage ──

FN(s_get) {
    const Json* v = impl(ctx).storage_get(text_arg(ctx, argc, argv, 0));
    if (!v || v->is_null()) return argc > 1 ? JS_DupValue(ctx, argv[1]) : JS_UNDEFINED;
    std::string s = v->dump();
    return JS_ParseJSON(ctx, s.c_str(), s.size(), "storage");
}
FN(s_set) {
    std::string key = text_arg(ctx, argc, argv, 0);
    if (!has(argc, argv, 1)) {
        impl(ctx).storage_remove(key);
        return JS_UNDEFINED;
    }
    JSValue s = JS_JSONStringify(ctx, argv[1], JS_UNDEFINED, JS_UNDEFINED);
    if (JS_IsException(s)) return JS_EXCEPTION;
    Json j;
    if (JS_IsString(s)) Json::parse(str(ctx, s), j);
    JS_FreeValue(ctx, s);
    impl(ctx).storage_set(key, j);
    return JS_UNDEFINED;
}
FN(s_keys) {
    UNUSED_ARGS;
    JSValue a = JS_NewArray(ctx);
    uint32_t i = 0;
    for (const auto& kv : impl(ctx).storage.items()) JS_SetPropertyUint32(ctx, a, i++, JS_NewStringLen(ctx, kv.first.data(), kv.first.size()));
    return a;
}
FN(s_save) {
    UNUSED_ARGS;
    impl(ctx).save();
    return JS_UNDEFINED;
}

// ── http ──

JSValue request(JSContext* ctx, int argc, JSValueConst* argv, const char* method, bool with_body) {
    std::string url = text_arg(ctx, argc, argv, 0);
    std::string body = with_body && has(argc, argv, 1) ? str(ctx, argv[1]) : "";
    std::string type = with_body && has(argc, argv, 2) ? str(ctx, argv[2]) : "";
    auto r = impl(ctx).http(method, url, body, type);
    JSValue o = obj2(ctx, "status", JS_NewInt32(ctx, (int)r.status), "body", JS_NewStringLen(ctx, r.body.data(), r.body.size()));
    JS_SetPropertyStr(ctx, o, "ok", JS_NewBool(ctx, r.error.empty() && r.status >= 200 && r.status < 300));
    JS_SetPropertyStr(ctx, o, "error", r.error.empty() ? JS_NULL : JS_NewStringLen(ctx, r.error.data(), r.error.size()));
    return o;
}
FN(h_get) { return request(ctx, argc, argv, "GET", false); }
FN(h_post) { return request(ctx, argc, argv, "POST", true); }

// ── app, console, require ──

FN(a_quit) {
    UNUSED_ARGS;
    impl(ctx).quit_asked = true;
    return JS_UNDEFINED;
}
FN(a_time) {
    UNUSED_ARGS;
    return JS_NewFloat64(ctx, impl(ctx).time);
}
FN(a_now) {
    UNUSED_ARGS;
    return JS_NewFloat64(ctx, (double)now_ms() / 1000.0);
}
FN(a_frame) {
    UNUSED_ARGS;
    return JS_NewInt64(ctx, (int64_t)impl(ctx).rt.frames());
}
FN(c_log) {
    std::string line;
    for (int i = 0; i < argc; i++) {
        if (i) line += ' ';
        if (JS_IsObject(argv[i]) && !JS_IsFunction(ctx, argv[i])) {
            JSValue s = JS_JSONStringify(ctx, argv[i], JS_UNDEFINED, JS_UNDEFINED);
            line += JS_IsString(s) ? str(ctx, s) : str(ctx, argv[i]);
            JS_FreeValue(ctx, s);
            if (JS_HasException(ctx)) JS_FreeValue(ctx, JS_GetException(ctx));
        } else {
            line += str(ctx, argv[i]);
        }
    }
    impl(ctx).print(line);
    return JS_UNDEFINED;
}

FN(l_require) {
    std::string name = text_arg(ctx, argc, argv, 0);
    while (starts_with(name, "./")) name = name.substr(2);
    std::string path = ends_with(name, ".js") ? name : name + ".js";
    JsScript& S = script(ctx);
    JSValue cached = JS_GetPropertyStr(ctx, S.modules, path.c_str());
    if (!JS_IsUndefined(cached)) return cached;
    const std::string* src = S.I.file(path);
    if (!src) {
        src = S.I.file(name + "/index.js");
        path = name + "/index.js";
    }
    if (!src) return JS_ThrowReferenceError(ctx, "module '%s' not found (looked for %s in the app)", name.c_str(), path.c_str());
    // CommonJS: the file's code is a function of (exports, require, module).
    std::string code = "(function (exports, require, module) {" + *src + "\n})";
    JSValue fn = JS_Eval(ctx, code.data(), code.size(), path.c_str(), JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(fn)) return fn;
    JSValue module = JS_NewObject(ctx);
    JSValue exports = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, module, "exports", JS_DupValue(ctx, exports));
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue req = JS_GetPropertyStr(ctx, global, "require");
    JSValue args[3] = {exports, req, module};
    JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 3, args);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, req);
    JS_FreeValue(ctx, global);
    JS_FreeValue(ctx, exports);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, module);
        return r;
    }
    JS_FreeValue(ctx, r);
    JSValue out = JS_GetPropertyStr(ctx, module, "exports");
    JS_FreeValue(ctx, module);
    JS_SetPropertyStr(ctx, S.modules, path.c_str(), JS_DupValue(ctx, out));
    return out;
}

struct Fn { const char* name; JSCFunction* fn; int args; };

void add(JSContext* ctx, JSValueConst global, const char* name, std::initializer_list<Fn> fns) {
    JSValue o = JS_NewObject(ctx);
    for (const auto& f : fns) JS_SetPropertyStr(ctx, o, f.name, JS_NewCFunction(ctx, f.fn, f.name, f.args));
    JS_SetPropertyStr(ctx, global, name, o);
}

bool JsScript::open() {
    rt = JS_NewRuntime();
    if (!rt) return false;
    JS_SetMemoryLimit(rt, 64u << 20);
    JS_SetMaxStackSize(rt, 1u << 20);
    JS_SetInterruptHandler(rt, interrupt, this);
    ctx = JS_NewContext(rt);
    if (!ctx) return false;
    JS_SetContextOpaque(ctx, this);
    modules = JS_NewObject(ctx);
    JSValue g = JS_GetGlobalObject(ctx);
    add(ctx, g, "gfx",
        {{"clear", g_clear, 1}, {"rect", g_rect, 5}, {"frame", g_frame, 6}, {"line", g_line, 6}, {"circle", g_circle, 5},
         {"text", g_text, 6}, {"measure", g_measure, 3}, {"image", g_image, 6}, {"imagesize", g_imagesize, 1},
         {"clip", g_clip, 4}, {"unclip", g_unclip, 0}});
    JSValue gfx = JS_GetPropertyStr(ctx, g, "gfx");
    JS_SetPropertyStr(ctx, gfx, "width", JS_NewInt32(ctx, kWidth));
    JS_SetPropertyStr(ctx, gfx, "height", JS_NewInt32(ctx, kHeight));
    JS_FreeValue(ctx, gfx);
    add(ctx, g, "input",
        {{"down", i_down, 1}, {"held", i_held, 1}, {"up", i_up, 1}, {"stick", i_stick, 1}, {"touch", i_touch, 0}, {"tap", i_tap, 0}});
    add(ctx, g, "ui",
        {{"panel", u_panel, 3}, {"title", u_title, 1}, {"text", u_text, 2}, {"button", u_button, 1}, {"toggle", u_toggle, 2},
         {"slider", u_slider, 5}, {"choice", u_choice, 3}, {"input", u_input, 2}, {"space", u_space, 1}, {"separator", u_separator, 0}});
    add(ctx, g, "storage", {{"get", s_get, 2}, {"set", s_set, 2}, {"keys", s_keys, 0}, {"save", s_save, 0}});
    add(ctx, g, "http", {{"get", h_get, 1}, {"post", h_post, 3}});
    add(ctx, g, "app", {{"quit", a_quit, 0}, {"time", a_time, 0}, {"now", a_now, 0}, {"frame", a_frame, 0}});
    JSValue app = JS_GetPropertyStr(ctx, g, "app");
    JS_SetPropertyStr(ctx, app, "id", JS_NewStringLen(ctx, I.info.id.data(), I.info.id.size()));
    JS_SetPropertyStr(ctx, app, "name", JS_NewStringLen(ctx, I.info.name.data(), I.info.name.size()));
    JS_SetPropertyStr(ctx, app, "version", JS_NewStringLen(ctx, I.info.version.data(), I.info.version.size()));
    JS_FreeValue(ctx, app);
    add(ctx, g, "console", {{"log", c_log, 1}, {"info", c_log, 1}, {"warn", c_log, 1}, {"error", c_log, 1}});
    JS_SetPropertyStr(ctx, g, "print", JS_NewCFunction(ctx, c_log, "print", 1));
    JS_SetPropertyStr(ctx, g, "require", JS_NewCFunction(ctx, l_require, "require", 1));
    JS_FreeValue(ctx, g);
    return true;
}

bool JsScript::settle(std::string& err) {
    JSContext* c2 = nullptr;
    for (int i = 0; i < 10000; i++) {
        int r = JS_ExecutePendingJob(rt, &c2);
        if (r == 0) return true;
        if (r < 0) {
            err = error_text(c2 ? c2 : ctx);
            return false;
        }
    }
    return true;
}

bool JsScript::run_main(const std::string& name, const std::string& src, std::string& err) {
    JSValue r = JS_Eval(ctx, src.data(), src.size(), name.c_str(), JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(r)) {
        err = error_text(ctx);
        return false;
    }
    JS_FreeValue(ctx, r);
    return settle(err);
}

bool JsScript::call(const char* fn, double dt, std::string& err) {
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue f = JS_GetPropertyStr(ctx, g, fn);
    bool ok = true;
    if (JS_IsFunction(ctx, f)) {
        JSValue arg = JS_NewFloat64(ctx, dt);
        JSValue r = JS_Call(ctx, f, g, dt >= 0 ? 1 : 0, &arg);
        if (JS_IsException(r)) {
            err = error_text(ctx);
            ok = false;
        }
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, f);
    JS_FreeValue(ctx, g);
    return ok && settle(err);
}

}  // namespace

std::unique_ptr<Script> make_js(Runtime::Impl& I) {
    auto s = std::make_unique<JsScript>(I);
    if (!s->open()) return nullptr;
    return s;
}

}  // namespace oc::miniapp
