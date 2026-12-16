// miniapp_lua.cpp: the agent's homebrew apps in Lua 5.4. The script gets gfx, input, ui,
// storage, http, json, app, print, require and a safe part of os; no files,
// no shell (the app's own storage and http are its way out).
//
// Lua reports errors with longjmp, which skips C++ destructors: each
// function below reads its arguments (which may raise errors) before it
// makes C++ objects.
#ifndef NXLUA_GLUE
#define NXLUA_GLUE   // the real malloc and free here: this state isn't a shell command's
#endif
#include <climits>
extern "C" {
#include "../third_party/lua/lua.h"
#include "../third_party/lua/lauxlib.h"
#include "../third_party/lua/lualib.h"
}

#include <cmath>
#include <csetjmp>
#include <cstdlib>
#include <cstring>

#include "miniapp_impl.hpp"
#include "util.hpp"

namespace oc::miniapp {

namespace {

constexpr size_t kMemoryCap = (size_t)64 << 20;
constexpr uint32_t kDefaultText = 0xFFEEEEEE;

struct LuaScript;
Runtime::Impl& impl(lua_State* L);

struct LuaScript : Script {
    Runtime::Impl& I;
    lua_State* L = nullptr;
    size_t bytes = 0;
    std::jmp_buf jb;
    explicit LuaScript(Runtime::Impl& i) : I(i) {}
    ~LuaScript() override {
        if (L) lua_close(L);
    }
    bool open();
    bool run_main(const std::string& name, const std::string& src, std::string& err) override;
    bool call(const char* fn, double dt, std::string& err) override;
};

LuaScript* script(lua_State* L) { return *(LuaScript**)lua_getextraspace(L); }
Runtime::Impl& impl(lua_State* L) { return script(L)->I; }

void* alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
    LuaScript* s = (LuaScript*)ud;
    if (nsize == 0) {
        if (ptr) s->bytes -= osize;
        ::free(ptr);
        return nullptr;
    }
    size_t old = ptr ? osize : 0;
    if (nsize > old && s->bytes + (nsize - old) > kMemoryCap) return nullptr;
    void* p = ::realloc(ptr, nsize);
    if (p) s->bytes = s->bytes - old + nsize;
    return p;
}

int panic(lua_State* L) { std::longjmp(script(L)->jb, 1); }

void hook(lua_State* L, lua_Debug* ar) {
    if (!impl(L).out_of_time()) return;
    // luaL_error's own position is the hook's; the script's is in ar.
    if (lua_getinfo(L, "Sl", ar) && ar->currentline > 0)
        luaL_error(L, "%s:%d: the script ran for too long (an endless loop?)", ar->short_src, ar->currentline);
    luaL_error(L, "the script ran for too long (an endless loop?)");
}

int traceback(lua_State* L) {
    const char* msg = lua_tostring(L, 1);
    if (!msg) msg = luaL_tolstring(L, 1, nullptr);
    luaL_traceback(L, L, msg, 1);
    return 1;
}

// ── Arguments ──

int ci(lua_State* L, int i) { return (int)std::floor(luaL_checknumber(L, i)); }
int oi(lua_State* L, int i, int def) { return lua_isnoneornil(L, i) ? def : ci(L, i); }

uint32_t lcolor(lua_State* L, int i, uint32_t def) {
    int t = lua_type(L, i);
    if (t == LUA_TNONE || t == LUA_TNIL) return def;
    if (t == LUA_TNUMBER) return color_from_number(lua_isinteger(L, i) ? (int64_t)lua_tointeger(L, i) : (int64_t)lua_tonumber(L, i));
    if (t == LUA_TSTRING) {
        size_t n;
        const char* s = lua_tolstring(L, i, &n);
        uint32_t c;
        if (color_from_string(std::string_view(s, n), c)) return c;
    }
    luaL_argerror(L, i, "a colour: 0xRRGGBB, 0xAARRGGBB or \"#rrggbb\"");
    return 0;
}

uint32_t lbutton(lua_State* L, int i) {
    size_t n;
    const char* s = luaL_checklstring(L, i, &n);
    uint32_t b = button_bit(std::string(s, n));
    if (!b) luaL_argerror(L, i, "a button: a b x y l r zl zr plus minus left right up down lstick rstick");
    return b;
}

// ── Lua values and JSON ──

Json to_json(lua_State* L, int idx, int depth) {
    idx = lua_absindex(L, idx);
    switch (lua_type(L, idx)) {
        case LUA_TBOOLEAN: return Json(lua_toboolean(L, idx) != 0);
        case LUA_TNUMBER:
            if (lua_isinteger(L, idx)) return Json((long long)lua_tointeger(L, idx));
            return Json(lua_tonumber(L, idx));
        case LUA_TSTRING: {
            size_t n;
            const char* s = lua_tolstring(L, idx, &n);
            return Json(std::string(s, n));
        }
        case LUA_TTABLE: {
            if (depth > 32 || !lua_checkstack(L, 4)) return Json();
            size_t n = lua_rawlen(L, idx), count = 0;
            bool arr = true;
            lua_pushnil(L);
            while (lua_next(L, idx)) {
                count++;
                if (!lua_isinteger(L, -2) || lua_tointeger(L, -2) < 1 || (size_t)lua_tointeger(L, -2) > n) arr = false;
                lua_pop(L, 1);
            }
            if (arr && n > 0 && count == n) {
                Json a = Json::array();
                for (size_t i = 1; i <= n; i++) {
                    lua_rawgeti(L, idx, (lua_Integer)i);
                    a.push_back(to_json(L, -1, depth + 1));
                    lua_pop(L, 1);
                }
                return a;
            }
            Json o = Json::object();
            lua_pushnil(L);
            while (lua_next(L, idx)) {
                std::string key;
                if (lua_type(L, -2) == LUA_TSTRING) {
                    size_t kn;
                    const char* k = lua_tolstring(L, -2, &kn);
                    key.assign(k, kn);
                } else if (lua_type(L, -2) == LUA_TNUMBER) {
                    lua_pushvalue(L, -2);   // a copy: tolstring changes what it converts
                    size_t kn;
                    const char* k = lua_tolstring(L, -1, &kn);
                    key.assign(k, kn);
                    lua_pop(L, 1);
                } else {
                    lua_pop(L, 1);
                    continue;
                }
                o[key] = to_json(L, -1, depth + 1);
                lua_pop(L, 1);
            }
            return o;
        }
        default: return Json();
    }
}

void push_json(lua_State* L, const Json& j, int depth = 0) {
    if (depth > 64 || !lua_checkstack(L, 3)) {
        lua_pushnil(L);
        return;
    }
    switch (j.type()) {
        case Json::Type::Bool: lua_pushboolean(L, j.boolean()); break;
        case Json::Type::Number: {
            double v = j.number();
            if (std::floor(v) == v && std::fabs(v) < 9e15) lua_pushinteger(L, (lua_Integer)v);
            else lua_pushnumber(L, v);
            break;
        }
        case Json::Type::String: lua_pushlstring(L, j.string_ref().data(), j.string_ref().size()); break;
        case Json::Type::Array: {
            lua_createtable(L, (int)j.size(), 0);
            lua_Integer i = 1;
            for (const auto& e : j.elements()) {
                push_json(L, e, depth + 1);
                lua_rawseti(L, -2, i++);
            }
            break;
        }
        case Json::Type::Object: {
            lua_createtable(L, 0, (int)j.size());
            for (const auto& [k, v] : j.items()) {
                lua_pushlstring(L, k.data(), k.size());
                push_json(L, v, depth + 1);
                lua_rawset(L, -3);
            }
            break;
        }
        default: lua_pushnil(L); break;
    }
}

// ── gfx ──

int g_clear(lua_State* L) {
    uint32_t c = lcolor(L, 1, 0xFF0A0A0A);
    impl(L).screen().clear(c);
    return 0;
}
int g_rect(lua_State* L) {
    int x = ci(L, 1), y = ci(L, 2), w = ci(L, 3), h = ci(L, 4);
    uint32_t c = lcolor(L, 5, kDefaultText);
    impl(L).screen().fill(x, y, w, h, c);
    return 0;
}
int g_frame(lua_State* L) {
    int x = ci(L, 1), y = ci(L, 2), w = ci(L, 3), h = ci(L, 4);
    uint32_t c = lcolor(L, 5, kDefaultText);
    int t = oi(L, 6, 1);
    impl(L).screen().frame(x, y, w, h, c, t);
    return 0;
}
int g_line(lua_State* L) {
    int x0 = ci(L, 1), y0 = ci(L, 2), x1 = ci(L, 3), y1 = ci(L, 4);
    uint32_t c = lcolor(L, 5, kDefaultText);
    int t = oi(L, 6, 1);
    impl(L).screen().line(x0, y0, x1, y1, c, t);
    return 0;
}
int g_circle(lua_State* L) {
    int x = ci(L, 1), y = ci(L, 2), r = ci(L, 3);
    uint32_t c = lcolor(L, 4, kDefaultText);
    bool filled = lua_isnoneornil(L, 5) ? true : lua_toboolean(L, 5);
    impl(L).screen().circle(x, y, r, c, filled);
    return 0;
}
int g_text(lua_State* L) {
    int x = ci(L, 1), y = ci(L, 2);
    size_t n;
    const char* s = luaL_checklstring(L, 3, &n);
    int size = oi(L, 4, 24);
    uint32_t c = lcolor(L, 5, kDefaultText);
    bool mono = lua_toboolean(L, 6);
    int end = impl(L).text(x, y, std::string(s, n), size, c, mono, 0);
    lua_pushinteger(L, end);
    return 1;
}
int g_measure(lua_State* L) {
    size_t n;
    const char* s = luaL_checklstring(L, 1, &n);
    int size = oi(L, 2, 24);
    bool mono = lua_toboolean(L, 3);
    Runtime::Impl& I = impl(L);
    int w = I.measure(std::string(s, n), size, mono);
    int lines = 1;
    for (size_t i = 0; i < n; i++) lines += s[i] == '\n';
    lua_pushinteger(L, w);
    lua_pushinteger(L, (lua_Integer)lines * I.font(mono).line(std::clamp(size, 6, 400)));
    return 2;
}
int g_image(lua_State* L) {
    size_t n;
    const char* p = luaL_checklstring(L, 1, &n);
    int x = ci(L, 2), y = ci(L, 3), w = oi(L, 4, 0), h = oi(L, 5, 0), a = oi(L, 6, 255);
    std::string err;
    bool ok = impl(L).image(std::string(p, n), x, y, w, h, a, err);
    if (!ok) {
        lua_pushlstring(L, err.data(), err.size());
        err.clear();
        err.shrink_to_fit();
        return lua_error(L);
    }
    return 0;
}
int g_imagesize(lua_State* L) {
    size_t n;
    const char* p = luaL_checklstring(L, 1, &n);
    int w = 0, h = 0;
    std::string err;
    if (!impl(L).image_size(std::string(p, n), w, h, err)) {
        lua_pushnil(L);
        lua_pushlstring(L, err.data(), err.size());
        return 2;
    }
    lua_pushinteger(L, w);
    lua_pushinteger(L, h);
    return 2;
}
int g_clip(lua_State* L) {
    int x = ci(L, 1), y = ci(L, 2), w = ci(L, 3), h = ci(L, 4);
    impl(L).screen().clip(x, y, w, h);
    return 0;
}
int g_unclip(lua_State* L) {
    impl(L).screen().unclip();
    return 0;
}

// ── input ──

int i_down(lua_State* L) {
    uint32_t b = lbutton(L, 1);
    lua_pushboolean(L, impl(L).is_down(b));
    return 1;
}
int i_held(lua_State* L) {
    uint32_t b = lbutton(L, 1);
    lua_pushboolean(L, impl(L).is_held(b));
    return 1;
}
int i_up(lua_State* L) {
    uint32_t b = lbutton(L, 1);
    lua_pushboolean(L, impl(L).is_up(b));
    return 1;
}
int i_stick(lua_State* L) {
    size_t n = 0;
    const char* s = luaL_optlstring(L, 1, "left", &n);
    bool right = n > 0 && (s[0] == 'r' || s[0] == 'R');
    const Pad& p = impl(L).pad;
    lua_pushnumber(L, right ? p.rx : p.lx);
    lua_pushnumber(L, right ? p.ry : p.ly);
    return 2;
}
int i_touch(lua_State* L) {
    const Pad& p = impl(L).pad;
    lua_pushboolean(L, p.touching);
    lua_pushinteger(L, p.tx);
    lua_pushinteger(L, p.ty);
    return 3;
}
int i_tap(lua_State* L) {
    Runtime::Impl& I = impl(L);
    if (!I.tap) return 0;
    lua_pushinteger(L, I.tap_x);
    lua_pushinteger(L, I.tap_y);
    return 2;
}

// ── ui ──

int u_panel(lua_State* L) {
    int x = ci(L, 1), y = ci(L, 2), w = oi(L, 3, kWidth - 2 * x);
    impl(L).ui_panel(x, y, w);
    return 0;
}
int u_title(lua_State* L) {
    size_t n;
    const char* s = luaL_checklstring(L, 1, &n);
    impl(L).ui_title(std::string(s, n));
    return 0;
}
int u_text(lua_State* L) {
    size_t n;
    const char* s = luaL_checklstring(L, 1, &n);
    uint32_t c = lcolor(L, 2, kDefaultText);
    impl(L).ui_text(std::string(s, n), c);
    return 0;
}
int u_button(lua_State* L) {
    size_t n;
    const char* s = luaL_checklstring(L, 1, &n);
    bool r = impl(L).ui_button(std::string(s, n));
    lua_pushboolean(L, r);
    return 1;
}
int u_toggle(lua_State* L) {
    size_t n;
    const char* s = luaL_checklstring(L, 1, &n);
    bool v = lua_toboolean(L, 2);
    bool r = impl(L).ui_toggle(std::string(s, n), v);
    lua_pushboolean(L, r);
    return 1;
}
int u_slider(lua_State* L) {
    size_t n;
    const char* s = luaL_checklstring(L, 1, &n);
    double v = luaL_checknumber(L, 2), lo = luaL_optnumber(L, 3, 0), hi = luaL_optnumber(L, 4, 100), step = luaL_optnumber(L, 5, 0);
    double r = impl(L).ui_slider(std::string(s, n), v, lo, hi, step);
    if (std::floor(r) == r && std::fabs(r) < 9e15) lua_pushinteger(L, (lua_Integer)r);
    else lua_pushnumber(L, r);
    return 1;
}
int u_choice(lua_State* L) {
    size_t n;
    const char* s = luaL_checklstring(L, 1, &n);
    luaL_checktype(L, 2, LUA_TTABLE);
    int index = oi(L, 3, 1);
    size_t count = lua_rawlen(L, 2);
    std::vector<std::string> opts;
    for (size_t i = 1; i <= count && i <= 1000; i++) {
        lua_rawgeti(L, 2, (lua_Integer)i);
        size_t on = 0;
        const char* o = lua_type(L, -1) == LUA_TSTRING || lua_type(L, -1) == LUA_TNUMBER ? lua_tolstring(L, -1, &on) : "?";
        opts.emplace_back(o, o == nullptr ? 0 : (on ? on : strlen(o)));
        lua_pop(L, 1);
    }
    int r = impl(L).ui_choice(std::string(s, n), opts, index - 1);
    lua_pushinteger(L, r + 1);
    return 1;
}
int u_input(lua_State* L) {
    size_t n, vn = 0;
    const char* s = luaL_checklstring(L, 1, &n);
    const char* v = luaL_optlstring(L, 2, "", &vn);
    std::string r = impl(L).ui_input(std::string(s, n), std::string(v, vn));
    lua_pushlstring(L, r.data(), r.size());
    return 1;
}
int u_space(lua_State* L) {
    int px = oi(L, 1, 16);
    impl(L).ui_space(px);
    return 0;
}
int u_separator(lua_State* L) {
    impl(L).ui_separator();
    return 0;
}

// ── storage, json ──

int s_get(lua_State* L) {
    size_t n;
    const char* k = luaL_checklstring(L, 1, &n);
    const Json* v = impl(L).storage_get(std::string(k, n));
    if (!v || v->is_null()) {
        lua_settop(L, 2);   // the default, or nil
        return 1;
    }
    push_json(L, *v);
    return 1;
}
int s_set(lua_State* L) {
    size_t n;
    const char* k = luaL_checklstring(L, 1, &n);
    if (lua_isnoneornil(L, 2)) impl(L).storage_remove(std::string(k, n));
    else impl(L).storage_set(std::string(k, n), to_json(L, 2, 0));
    return 0;
}
int s_keys(lua_State* L) {
    const Json& s = impl(L).storage;
    lua_createtable(L, (int)s.size(), 0);
    lua_Integer i = 1;
    for (const auto& kv : s.items()) {
        lua_pushlstring(L, kv.first.data(), kv.first.size());
        lua_rawseti(L, -2, i++);
    }
    return 1;
}
int s_save(lua_State* L) {
    impl(L).save();
    return 0;
}
int j_encode(lua_State* L) {
    luaL_checkany(L, 1);
    std::string s = to_json(L, 1, 0).dump();
    lua_pushlstring(L, s.data(), s.size());
    return 1;
}
int j_decode(lua_State* L) {
    size_t n;
    const char* s = luaL_checklstring(L, 1, &n);
    Json j;
    std::string err;
    if (!Json::parse(std::string_view(s, n), j, &err, false)) {
        lua_pushnil(L);
        lua_pushlstring(L, err.data(), err.size());
        return 2;
    }
    push_json(L, j);
    return 1;
}

// ── http ──

int h_request(lua_State* L, const char* method, int body_at) {
    size_t un, bn = 0, tn = 0;
    const char* url = luaL_checklstring(L, 1, &un);
    const char* body = body_at ? luaL_optlstring(L, body_at, "", &bn) : "";
    const char* type = body_at ? luaL_optlstring(L, body_at + 1, "", &tn) : "";
    auto r = impl(L).http(method, std::string(url, un), std::string(body, bn), std::string(type, tn));
    if (!r.error.empty()) {
        lua_pushnil(L);
        lua_pushlstring(L, r.error.data(), r.error.size());
        return 2;
    }
    lua_pushlstring(L, r.body.data(), r.body.size());
    lua_pushinteger(L, r.status);
    return 2;
}
int h_get(lua_State* L) { return h_request(L, "GET", 0); }
int h_post(lua_State* L) { return h_request(L, "POST", 2); }

// ── app, print, require ──

int a_quit(lua_State* L) {
    impl(L).quit_asked = true;
    return 0;
}
int a_time(lua_State* L) {
    lua_pushnumber(L, impl(L).time);
    return 1;
}
int a_now(lua_State* L) {
    lua_pushnumber(L, (double)now_ms() / 1000.0);
    return 1;
}
int a_frame(lua_State* L) {
    lua_pushinteger(L, (lua_Integer)impl(L).rt.frames());
    return 1;
}

int l_print(lua_State* L) {
    int n = lua_gettop(L);
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (int i = 1; i <= n; i++) {
        if (i > 1) luaL_addchar(&b, '\t');
        luaL_tolstring(L, i, nullptr);
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    size_t len;
    const char* s = lua_tolstring(L, -1, &len);
    impl(L).print(std::string(s, len));
    return 0;
}

int l_require(lua_State* L) {
    size_t n;
    const char* name = luaL_checklstring(L, 1, &n);
    if (n > 200) return luaL_error(L, "module name too long");
    lua_getfield(L, LUA_REGISTRYINDEX, "miniapp.modules");
    lua_getfield(L, -1, name);
    if (!lua_isnil(L, -1)) return 1;
    lua_pop(L, 1);
    char path[256], alt[256];
    size_t k = 0;
    for (size_t i = 0; i < n; i++) path[k++] = name[i] == '.' ? '/' : name[i];
    path[k] = 0;
    snprintf(alt, sizeof alt, "%s/init.lua", path);
    if (!(k > 4 && strcmp(path + k - 4, ".lua") == 0)) strcat(path, ".lua");
    Runtime::Impl& I = impl(L);
    const char* which = path;
    const std::string* src = I.file(path);
    if (!src) {
        src = I.file(alt);
        which = alt;
    }
    if (!src) return luaL_error(L, "module '%s' not found (looked for %s in the app)", name, path);
    char chunk[260];
    snprintf(chunk, sizeof chunk, "@%s", which);
    if (luaL_loadbufferx(L, src->data(), src->size(), chunk, "t") != LUA_OK) return lua_error(L);
    lua_pushstring(L, name);
    lua_call(L, 1, 1);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_pushboolean(L, 1);
    }
    lua_pushvalue(L, -1);
    lua_setfield(L, -3, name);
    return 1;
}

void table(lua_State* L, const char* name, const luaL_Reg* fns) {
    lua_newtable(L);
    luaL_setfuncs(L, fns, 0);
    lua_setglobal(L, name);
}

const luaL_Reg kGfx[] = {{"clear", g_clear}, {"rect", g_rect},     {"frame", g_frame},         {"line", g_line},
                         {"circle", g_circle}, {"text", g_text},   {"measure", g_measure},     {"image", g_image},
                         {"imagesize", g_imagesize}, {"clip", g_clip}, {"unclip", g_unclip}, {nullptr, nullptr}};
const luaL_Reg kInput[] = {{"down", i_down},   {"held", i_held}, {"up", i_up}, {"stick", i_stick},
                           {"touch", i_touch}, {"tap", i_tap},   {nullptr, nullptr}};
const luaL_Reg kUi[] = {{"panel", u_panel},   {"title", u_title},   {"text", u_text},           {"button", u_button},
                        {"toggle", u_toggle}, {"slider", u_slider}, {"choice", u_choice},       {"input", u_input},
                        {"space", u_space},   {"separator", u_separator}, {nullptr, nullptr}};
const luaL_Reg kStorage[] = {{"get", s_get}, {"set", s_set}, {"keys", s_keys}, {"save", s_save}, {nullptr, nullptr}};
const luaL_Reg kJson[] = {{"encode", j_encode}, {"decode", j_decode}, {nullptr, nullptr}};
const luaL_Reg kHttp[] = {{"get", h_get}, {"post", h_post}, {nullptr, nullptr}};
const luaL_Reg kApp[] = {{"quit", a_quit}, {"time", a_time}, {"now", a_now}, {"frame", a_frame}, {nullptr, nullptr}};

int setup(lua_State* L) {
    luaL_requiref(L, "_G", luaopen_base, 1);
    luaL_requiref(L, "coroutine", luaopen_coroutine, 1);
    luaL_requiref(L, "table", luaopen_table, 1);
    luaL_requiref(L, "string", luaopen_string, 1);
    luaL_requiref(L, "math", luaopen_math, 1);
    luaL_requiref(L, "utf8", luaopen_utf8, 1);
    luaL_requiref(L, "os", luaopen_os, 1);
    lua_settop(L, 0);
    // What reaches the shell or the files goes.
    const char* gone_os[] = {"execute", "exit", "getenv", "remove", "rename", "tmpname", "setlocale"};
    lua_getglobal(L, "os");
    for (const char* k : gone_os) {
        lua_pushnil(L);
        lua_setfield(L, -2, k);
    }
    lua_pop(L, 1);
    for (const char* k : {"dofile", "loadfile", "warn"}) {
        lua_pushnil(L);
        lua_setglobal(L, k);
    }
    lua_register(L, "print", l_print);
    lua_register(L, "require", l_require);
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, "miniapp.modules");
    table(L, "gfx", kGfx);
    lua_getglobal(L, "gfx");
    lua_pushinteger(L, kWidth);
    lua_setfield(L, -2, "width");
    lua_pushinteger(L, kHeight);
    lua_setfield(L, -2, "height");
    lua_pop(L, 1);
    table(L, "input", kInput);
    table(L, "ui", kUi);
    table(L, "storage", kStorage);
    table(L, "json", kJson);
    table(L, "http", kHttp);
    table(L, "app", kApp);
    Runtime::Impl& I = impl(L);
    lua_getglobal(L, "app");
    lua_pushlstring(L, I.info.id.data(), I.info.id.size());
    lua_setfield(L, -2, "id");
    lua_pushlstring(L, I.info.name.data(), I.info.name.size());
    lua_setfield(L, -2, "name");
    lua_pushlstring(L, I.info.version.data(), I.info.version.size());
    lua_setfield(L, -2, "version");
    lua_pop(L, 1);
    // Text chunks only: precompiled ones can crash Lua.
    luaL_dostring(L, "do local l = load; load = function(c, n, m, e) return l(c, n, 't', e) end end");
    return 0;
}

bool LuaScript::open() {
    L = lua_newstate(alloc, this);
    if (!L) return false;
    *(LuaScript**)lua_getextraspace(L) = this;
    lua_atpanic(L, panic);
    if (setjmp(jb) != 0) return false;
    lua_pushcfunction(L, setup);
    if (lua_pcall(L, 0, 0, 0) != LUA_OK) return false;
    lua_sethook(L, hook, LUA_MASKCOUNT, 20000);
    return true;
}

std::string pop_error(lua_State* L) {
    size_t n = 0;
    const char* s = lua_tolstring(L, -1, &n);
    std::string e = s ? std::string(s, n) : std::string("error");
    lua_pop(L, 1);
    // The message and a few lines of where it happened.
    auto lines = split_lines(e);
    std::string out;
    int kept = 0;
    for (const auto& l : lines) {
        if (contains(l, "[C]: in ?") || contains(l, "in function <")) continue;
        if (kept++ >= 5) break;
        out += (out.empty() ? "" : "\n") + l;
    }
    return out;
}

bool LuaScript::run_main(const std::string& name, const std::string& src, std::string& err) {
    if (setjmp(jb) != 0) {
        err = "Lua ran out of memory";
        return false;
    }
    lua_settop(L, 0);
    lua_pushcfunction(L, traceback);
    std::string chunk = "@" + name;
    int st = luaL_loadbufferx(L, src.data(), src.size(), chunk.c_str(), "t");
    if (st == LUA_OK) st = lua_pcall(L, 0, 0, 1);
    if (st != LUA_OK) {
        err = pop_error(L);
        return false;
    }
    lua_settop(L, 0);
    return true;
}

bool LuaScript::call(const char* fn, double dt, std::string& err) {
    if (setjmp(jb) != 0) {
        err = "Lua ran out of memory";
        return false;
    }
    lua_settop(L, 0);
    lua_pushcfunction(L, traceback);
    if (lua_getglobal(L, fn) != LUA_TFUNCTION) {
        lua_settop(L, 0);
        return true;
    }
    int nargs = 0;
    if (dt >= 0) {
        lua_pushnumber(L, dt);
        nargs = 1;
    }
    if (lua_pcall(L, nargs, 0, 1) != LUA_OK) {
        err = pop_error(L);
        lua_settop(L, 0);
        return false;
    }
    lua_settop(L, 0);
    return true;
}

}  // namespace

std::unique_ptr<Script> make_lua(Runtime::Impl& I) {
    auto s = std::make_unique<LuaScript>(I);
    if (!s->open()) return nullptr;
    return s;
}

}  // namespace oc::miniapp
