// nxsh_wasm.cpp — node's WebAssembly, on wasm3 (src/third_party/wasm3).
//
// romfs/js/node/internal_wasm.js is the WebAssembly namespace: the
// constructors, the checks of their arguments, the linking checks and V8's
// messages. Under it is one wasm3 runtime for the node run, which every
// instance is loaded into, so that instances can share functions, memories,
// tables, globals and tags. An import is linked to the object it was given
// directly (wasm3's own linking goes by module name). These are the natives:
//
// nx.wasmInit(helpers)          the run's store, and the JS functions the
//                               conversions call (see Helper)
// nx.wasmCompile(bytes, keep)   parses the module and validates every body:
//                               its id (kept), or true; or why it is invalid
// nx.wasmImportOk(module, kind, n, id)
//                               whether the module's n-th import of a kind
//                               (0 function, 3 global, 4 tag) takes that object:
//                               0 yes, 1 not its type, 2 not its mutability
// nx.wasmInstantiate(module, funcs, memories, tables, globals, tags)
//                               a new instance, its imports' objects given by
//                               kind (a function is an id or a JS function):
//                               its exports, [name, kind, id, ...], or
//                               [1 RuntimeError | 2 RangeError, message]
// nx.wasmHolder(bytes)          a module with no imports, loaded: what a
//                               Memory, Table, Global or Tag made in JS is
// nx.wasmFunction(id)           a new object for an exported function
// nx.wasmMemoryBuffer(id), nx.wasmMemoryGrow(id, delta), nx.wasmMemoryInfo(id)
// nx.wasmTableGet(id, i), nx.wasmTableSet(id, i, v), nx.wasmTableGrow(id, n, v),
// nx.wasmTableInfo(id)
// nx.wasmGlobalGet(id), nx.wasmGlobalSet(id, v), nx.wasmGlobalInfo(id)
// nx.wasmTagInfo(id), nx.wasmJSTag()
//
// Values the natives take and give are "raw": a number (i32, f32, f64), a
// BigInt (i64), or an id: a function's (0 for null) or an externref's, which
// internal_wasm.js keeps. Only an exported function's call and an import's
// call convert values the way V8 does, here, with the helpers' help.

#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "../third_party/quickjs/quickjs.h"
#include "nxsh_wasi.hpp"

#include "m3_env.h"
#include "m3_compile.h"
#include "m3_exception.h"
#include "m3_validate.h"

// m3_env.c's, which its headers leave out: a constant expression's value.
extern "C" M3Result EvaluateExpression(IM3Module i_module, void* o_expressed, m3type_t i_type, bytes_t* io_bytes,
                                       cbytes_t i_end);

namespace oc::nxsh {

bool js_wasm_should_stop();          // nxsh_js.cpp: the run is cancelled or out of time
const char* js_wasm_stack_floor();   // nxsh_js.cpp: how deep native code may go

namespace {

#define WA_FN(name) JSValue name(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
#define ARG(i) ((i) < argc ? argv[i] : JS_UNDEFINED)

// What a host function's caller is told when it must unwind without any
// try_table catching it: a JS exception that wasm may not catch (one an
// uncatchable trap or the run's end made), kept in Store::pending.
const char kHostAbort[] = "[trap] host abort";
// m3_Yield's answer once the run is cancelled or out of time.
const char kInterrupted[] = "[trap] interrupted";

// The JS functions conversions call, from internal_wasm.js.
enum Helper {
    H_TO_BIGINT,    // (v) -> BigInt, as V8's ToBigInt64 does it
    H_EXTERN_ID,    // (v) -> the externref's id
    H_EXTERN_VALUE, // (id) -> the value
    H_FUNC_ID,      // (v) -> a function's id, 0 for null; throws for anything else
    H_FUNC_VALUE,   // (id) -> the exported function's object
    H_RESULTS,      // (v, n) -> n values from an iterable (a multi-value return)
    H_THROWN,       // (e) -> [tag id, raw payload...] to throw it into wasm, or null
    H_EXCEPTION,    // (tag id, [raw payload]) -> a WebAssembly.Exception
    H_TRAP,         // (message, isStackOverflow) -> the error a trap throws
    H_COUNT
};

struct HostFn {
    JSValue fn;
};

struct Module {
    std::unique_ptr<std::vector<uint8_t>> bytes;   // wasm3 keeps pointers into them
    IM3Module parsed = nullptr;                    // never loaded: its imports' types
};

struct Store {
    JSContext* ctx = nullptr;
    IM3Environment env = nullptr;
    IM3Runtime rt = nullptr;
    JSValue helper[H_COUNT];
    std::vector<Module> modules;
    std::vector<std::unique_ptr<std::vector<uint8_t>>> loaded;   // bytes of loaded modules
    std::vector<std::unique_ptr<HostFn>> hosts;
    // The objects JS can name, by id (0 is none)
    std::vector<IM3Function> funcs{nullptr};
    std::unordered_map<IM3Function, uint32_t> func_ids;
    std::vector<IM3Memory> mems{nullptr};
    std::unordered_map<IM3Memory, uint32_t> mem_ids;
    std::vector<IM3Table> tables{nullptr};
    std::unordered_map<IM3Table, uint32_t> table_ids;
    std::vector<IM3Global> globals{nullptr};
    std::unordered_map<IM3Global, uint32_t> global_ids;
    std::vector<IM3Tag> tags{nullptr};
    std::unordered_map<IM3Tag, uint32_t> tag_ids;
    IM3Tag js_tag = nullptr;                       // WebAssembly.JSTag
    // A memory's buffer, until the memory grows; and every SharedArrayBuffer
    // a shared memory gave, which see its bytes when it moves
    std::unordered_map<IM3Memory, JSValue> buffers;
    std::unordered_multimap<IM3Memory, JSValue> shared;
    JSValue pending = JS_UNDEFINED;                // see kHostAbort
    bool has_pending = false, pending_uncatchable = false;
};

thread_local std::unordered_map<JSRuntime*, Store*> g_stores;
thread_local unsigned g_ticks = 0;

Store* store_of(JSContext* ctx) {
    auto it = g_stores.find(JS_GetRuntime(ctx));
    return it == g_stores.end() ? nullptr : it->second;
}

#define STORE()                                                                 \
    Store* s = store_of(ctx);                                                   \
    if (!s) return JS_ThrowInternalError(ctx, "WebAssembly is not initialized")

template <class T>
uint32_t id_of(std::vector<T>& v, std::unordered_map<T, uint32_t>& ids, T p) {
    if (!p) return 0;
    auto it = ids.find(p);
    if (it != ids.end()) return it->second;
    uint32_t id = (uint32_t)v.size();
    v.push_back(p);
    ids.emplace(p, id);
    return id;
}

IM3Global canon(IM3Global g) {
    while (g && g->resolved) g = g->resolved;
    return g;
}
IM3Tag canon(IM3Tag t) {
    while (t && t->resolved) t = t->resolved;
    return t;
}

uint32_t func_id(Store* s, IM3Function f) {
    return f ? id_of(s->funcs, s->func_ids, Function_Implementation(f)) : 0;
}
uint32_t tag_id(Store* s, IM3Tag t) { return id_of(s->tags, s->tag_ids, canon(t)); }

template <class T>
T lookup(JSContext* ctx, std::vector<T>& v, JSValueConst id) {
    uint32_t n = 0;
    if (JS_ToUint32(ctx, &n, id) || n == 0 || n >= v.size()) return nullptr;
    return v[n];
}

JSValue call_helper(Store* s, Helper h, int argc, JSValueConst* argv) {
    return JS_Call(s->ctx, s->helper[h], JS_UNDEFINED, argc, argv);
}

// The bytes of a Uint8Array or ArrayBuffer.
bool get_bytes(JSContext* ctx, JSValueConst v, const uint8_t** p, size_t* n) {
    size_t sz = 0;
    if (JS_IsObject(v)) {
        JSValue ab = JS_GetPropertyStr(ctx, v, "buffer");
        if (!JS_IsException(ab) && !JS_IsUndefined(ab)) {
            size_t off = 0, len = 0, bpe = 0;
            JSValue tb = JS_GetTypedArrayBuffer(ctx, v, &off, &len, &bpe);
            JS_FreeValue(ctx, ab);
            if (!JS_IsException(tb)) {
                uint8_t* b = JS_GetArrayBuffer(ctx, &sz, tb);
                JS_FreeValue(ctx, tb);
                if (b || len == 0) {
                    *p = b ? b + off : (const uint8_t*)"";
                    *n = len;
                    return true;
                }
            }
            JS_FreeValue(ctx, JS_GetException(ctx));
        } else {
            JS_FreeValue(ctx, JS_IsException(ab) ? JS_GetException(ctx) : ab);
        }
    }
    uint8_t* b = JS_GetArrayBuffer(ctx, &sz, v);
    if (!b) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return false;
    }
    *p = b;
    *n = sz;
    return true;
}

// ── Values ──

// A slot's value as a raw value.
JSValue raw_value(Store* s, uint8_t base, uint64_t slot) {
    JSContext* ctx = s->ctx;
    switch (base) {
    case c_m3Type_i32: return JS_NewInt32(ctx, (int32_t)(uint32_t)slot);
    case c_m3Type_i64: return JS_NewBigInt64(ctx, (int64_t)slot);
    case c_m3Type_f32: {
        float f;
        uint32_t u = (uint32_t)slot;
        memcpy(&f, &u, 4);
        return JS_NewFloat64(ctx, (double)f);
    }
    case c_m3Type_f64: {
        double d;
        memcpy(&d, &slot, 8);
        return JS_NewFloat64(ctx, d);
    }
    case c_m3Type_funcref: return JS_NewUint32(ctx, func_id(s, (IM3Function)(uintptr_t)slot));
    case c_m3Type_externref: return JS_NewFloat64(ctx, (double)slot);
    default: return JS_NULL;
    }
}

// A raw value into a slot; false (with a TypeError) if it is not one.
bool raw_slot(Store* s, uint8_t base, JSValueConst v, uint64_t* out) {
    JSContext* ctx = s->ctx;
    switch (base) {
    case c_m3Type_i32: {
        int32_t i = 0;
        if (JS_ToInt32(ctx, &i, v)) return false;
        *out = (uint32_t)i;
        return true;
    }
    case c_m3Type_i64: {
        int64_t i = 0;
        if (JS_ToBigInt64(ctx, &i, v)) return false;
        *out = (uint64_t)i;
        return true;
    }
    case c_m3Type_f32: {
        double d = 0;
        if (JS_ToFloat64(ctx, &d, v)) return false;
        float f = (float)d;
        uint32_t u;
        memcpy(&u, &f, 4);
        *out = u;
        return true;
    }
    case c_m3Type_f64: {
        double d = 0;
        if (JS_ToFloat64(ctx, &d, v)) return false;
        memcpy(out, &d, 8);
        return true;
    }
    case c_m3Type_funcref: {
        uint32_t id = 0;
        if (JS_ToUint32(ctx, &id, v)) return false;
        *out = (id && id < s->funcs.size()) ? (uint64_t)(uintptr_t)s->funcs[id] : 0;
        return true;
    }
    case c_m3Type_externref: {
        double d = 0;
        if (JS_ToFloat64(ctx, &d, v)) return false;
        *out = (uint64_t)d;
        return true;
    }
    default: JS_ThrowTypeError(ctx, "type incompatibility when transforming from/to JS"); return false;
    }
}

// A slot's value as JS sees it (V8's ToJSValue).
JSValue js_value(Store* s, uint8_t base, uint64_t slot) {
    JSContext* ctx = s->ctx;
    if (base == c_m3Type_funcref || base == c_m3Type_externref) {
        if (!slot) return JS_NULL;
        JSValue id = raw_value(s, base, slot);
        JSValue v = call_helper(s, base == c_m3Type_funcref ? H_FUNC_VALUE : H_EXTERN_VALUE, 1, &id);
        JS_FreeValue(ctx, id);
        return v;
    }
    return raw_value(s, base, slot);
}

// A JS value into a slot (V8's ToWebAssemblyValue); false with an exception.
bool js_slot(Store* s, uint8_t base, JSValueConst v, uint64_t* out) {
    JSContext* ctx = s->ctx;
    switch (base) {
    case c_m3Type_i32:
        if (JS_VALUE_GET_TAG(v) == JS_TAG_INT) {
            *out = (uint32_t)JS_VALUE_GET_INT(v);
            return true;
        }
        return raw_slot(s, base, v, out);
    case c_m3Type_f32:
    case c_m3Type_f64: return raw_slot(s, base, v, out);
    case c_m3Type_i64: {
        if (JS_IsBigInt(ctx, v)) return raw_slot(s, base, v, out);
        JSValue b = call_helper(s, H_TO_BIGINT, 1, &v);
        if (JS_IsException(b)) return false;
        bool ok = raw_slot(s, base, b, out);
        JS_FreeValue(ctx, b);
        return ok;
    }
    case c_m3Type_funcref:
    case c_m3Type_externref: {
        if (base == c_m3Type_externref && JS_IsNull(v)) {
            *out = 0;
            return true;
        }
        JSValue id = call_helper(s, base == c_m3Type_funcref ? H_FUNC_ID : H_EXTERN_ID, 1, &v);
        if (JS_IsException(id)) return false;
        bool ok = raw_slot(s, base, id, out);
        JS_FreeValue(ctx, id);
        return ok;
    }
    default: JS_ThrowTypeError(ctx, "type incompatibility when transforming from/to JS"); return false;
    }
}

bool js_type_ok(uint8_t base) {
    return base == c_m3Type_i32 || base == c_m3Type_i64 || base == c_m3Type_f32 || base == c_m3Type_f64 ||
           base == c_m3Type_funcref || base == c_m3Type_externref;
}

uint8_t arg_type(IM3FuncType t, unsigned i) { return BaseTypeOf(t->types[t->numRets + i]); }
uint8_t ret_type(IM3FuncType t, unsigned i) { return BaseTypeOf(t->types[i]); }

// The wasm binary code of a value type, as internal_wasm.js names them.
int type_code(m3type_t t) {
    switch (BaseTypeOf(t)) {
    case c_m3Type_i32: return 0x7f;
    case c_m3Type_i64: return 0x7e;
    case c_m3Type_f32: return 0x7d;
    case c_m3Type_f64: return 0x7c;
    case c_m3Type_v128: return 0x7b;
    case c_m3Type_funcref: return 0x70;
    case c_m3Type_externref: return 0x6f;
    case c_m3Type_exnref: return 0x69;
    default: return 0;
    }
}

// ── Errors ──

void set_pending(Store* s, JSValue ex, bool uncatchable) {
    if (s->has_pending) JS_FreeValue(s->ctx, s->pending);
    s->pending = ex;
    s->has_pending = true;
    s->pending_uncatchable = uncatchable;
}

// V8's message for a trap.
const char* trap_message(M3Result r) {
    if (r == m3Err_trapUnreachable) return "unreachable";
    if (r == m3Err_trapOutOfBoundsMemoryAccess) return "memory access out of bounds";
    if (r == m3Err_trapDivisionByZero) return "divide by zero";
    if (r == m3Err_trapRemainderByZero) return "remainder by zero";
    if (r == m3Err_trapIntegerOverflow) return "divide result unrepresentable";
    if (r == m3Err_trapIntegerConversion) return "float unrepresentable in integer range";
    if (r == m3Err_trapIndirectCallTypeMismatch || r == m3Err_trapTableElementIsNull)
        return "null function or function signature mismatch";
    if (r == m3Err_trapTableIndexOutOfRange || r == m3Err_trapTableOutOfBounds) return "table index is out of bounds";
    if (r == m3Err_trapNullReference || r == m3Err_trapNullFunctionRef) return "dereferencing a null pointer";
    if (r == m3Err_trapUnalignedAtomic) return "operation does not support unaligned accesses";
    if (r == m3Err_trapExpectedSharedMemory) return "atomics wait on unshared memory";
    if (r == m3Err_trapWaitForever) return "wait would block forever";
    if (!strncmp(r, "[trap] ", 7)) return r + 7;
    return r;
}

// Throws what a call that ended with r throws in JS.
JSValue throw_result(Store* s, M3Result r) {
    JSContext* ctx = s->ctx;
    if (r == kHostAbort && s->has_pending) {
        JSValue ex = s->pending;
        bool unc = s->pending_uncatchable;
        s->has_pending = false;
        s->pending = JS_UNDEFINED;
        JS_Throw(ctx, ex);
        if (unc) JS_SetUncatchableException(ctx, true);
        return JS_EXCEPTION;
    }
    if (r == kInterrupted) {
        JS_ThrowInternalError(ctx, "interrupted");
        JS_SetUncatchableException(ctx, true);
        return JS_EXCEPTION;
    }
    if (r == m3Err_trapUncaughtException) {
        IM3Tag tag = canon(m3_GetExceptionTag(s->rt));
        if (tag) {
            uint32_t n = m3_GetTagArgCount(tag);
            std::vector<uint64_t> vals(n + 1, 0);
            std::vector<const void*> ptrs(n + 1);
            for (uint32_t i = 0; i < n; i++) ptrs[i] = &vals[i];
            m3_GetExceptionArgs(s->rt, n, ptrs.data());
            if (tag == s->js_tag && n == 1) return JS_Throw(ctx, js_value(s, c_m3Type_externref, vals[0]));
            JSValue arr = JS_NewArray(ctx);
            for (uint32_t i = 0; i < n; i++)
                JS_SetPropertyUint32(ctx, arr, i, raw_value(s, (uint8_t)m3_GetTagArgType(tag, i), vals[i]));
            JSValue args[2] = {JS_NewUint32(ctx, tag_id(s, tag)), arr};
            JSValue e = call_helper(s, H_EXCEPTION, 2, args);
            JS_FreeValue(ctx, args[0]);
            JS_FreeValue(ctx, arr);
            if (JS_IsException(e)) return e;
            return JS_Throw(ctx, e);
        }
    }
    bool stack = r == m3Err_trapStackOverflow;
    JSValue args[2] = {JS_NewString(ctx, stack ? "Maximum call stack size exceeded" : trap_message(r)),
                       JS_NewBool(ctx, stack)};
    JSValue e = call_helper(s, H_TRAP, 2, args);
    JS_FreeValue(ctx, args[0]);
    if (JS_IsException(e)) return e;
    return JS_Throw(ctx, e);
}

// ── Calls into wasm ──

thread_local Store* g_active = nullptr;

M3Result run(Store* s, IM3Function f, uint32_t n, const void** ptrs) {
    if (!f->compiled) {
        M3Result r = CompileFunction(f);
        if (r) return r;
    }
    Store* outer = g_active;
    g_active = s;
    if (s->rt->callNesting == 0) s->rt->stackLimit = (void*)js_wasm_stack_floor();
    M3Result r = m3_Call(f, n, ptrs);
    g_active = outer;
    return r;
}

// An exported function's call: data[0] is its id.
JSValue export_call(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int, JSValue* data) {
    STORE();
    IM3Function f = lookup(ctx, s->funcs, data[0]);
    if (!f) return JS_ThrowInternalError(ctx, "not a WebAssembly function");
    IM3FuncType t = f->funcType;
    unsigned na = t->numArgs, nr = t->numRets;
    for (unsigned i = 0; i < na; i++)
        if (!js_type_ok(arg_type(t, i))) return JS_ThrowTypeError(ctx, "type incompatibility when transforming from/to JS");
    for (unsigned i = 0; i < nr; i++)
        if (!js_type_ok(ret_type(t, i))) return JS_ThrowTypeError(ctx, "type incompatibility when transforming from/to JS");
    uint64_t small[8];
    std::vector<uint64_t> big;
    uint64_t* vals = small;
    if (na > 8 || nr > 8) {
        big.resize(na > nr ? na : nr);
        vals = big.data();
    }
    const void* ptrs_small[8];
    std::vector<const void*> ptrs_big;
    const void** ptrs = ptrs_small;
    if (na > 8 || nr > 8) {
        ptrs_big.resize(na > nr ? na : nr);
        ptrs = ptrs_big.data();
    }
    for (unsigned i = 0; i < na; i++) {
        vals[i] = 0;
        if (!js_slot(s, arg_type(t, i), i < (unsigned)argc ? argv[i] : JS_UNDEFINED, &vals[i])) return JS_EXCEPTION;
        ptrs[i] = &vals[i];
    }
    M3Result r = run(s, f, na, ptrs);
    if (r) return throw_result(s, r);
    if (nr == 0) return JS_UNDEFINED;
    for (unsigned i = 0; i < nr; i++) {
        vals[i] = 0;
        ptrs[i] = &vals[i];
    }
    m3_GetResults(f, nr, ptrs);
    if (nr == 1) return js_value(s, ret_type(t, 0), vals[0]);
    JSValue arr = JS_NewArray(ctx);
    for (unsigned i = 0; i < nr; i++) {
        JSValue v = js_value(s, ret_type(t, i), vals[i]);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, arr);
            return v;
        }
        JS_SetPropertyUint32(ctx, arr, i, v);
    }
    return arr;
}

// ── Calls out of wasm: an import that is a JS function ──

// The JS exception now pending, thrown into wasm: as a WebAssembly.Exception's
// tag and payload, or as anything else under JSTag; or, for what wasm may not
// catch, unwound as a trap.
const void* host_threw(Store* s) {
    JSContext* ctx = s->ctx;
    bool uncatchable = JS_IsUncatchableException(ctx);
    JSValue ex = JS_GetException(ctx);
    if (!uncatchable) {
        JSValue info = call_helper(s, H_THROWN, 1, &ex);
        if (JS_IsException(info)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
        } else if (JS_IsArray(ctx, info)) {
            JSValue tv = JS_GetPropertyUint32(ctx, info, 0);
            IM3Tag tag = canon(lookup(ctx, s->tags, tv));
            JS_FreeValue(ctx, tv);
            if (tag) {
                uint32_t n = m3_GetTagArgCount(tag);
                std::vector<uint64_t> vals(n + 1, 0);
                std::vector<const void*> ptrs(n + 1);
                bool ok = true;
                for (uint32_t i = 0; i < n && ok; i++) {
                    JSValue v = JS_GetPropertyUint32(ctx, info, i + 1);
                    ok = raw_slot(s, (uint8_t)m3_GetTagArgType(tag, i), v, &vals[i]);
                    JS_FreeValue(ctx, v);
                    ptrs[i] = &vals[i];
                }
                JS_FreeValue(ctx, info);
                if (ok) {
                    JS_FreeValue(ctx, ex);
                    return m3_ThrowException(s->rt, tag, n, ptrs.data());
                }
                JS_FreeValue(ctx, JS_GetException(ctx));
                info = JS_UNDEFINED;
            }
        }
        JS_FreeValue(ctx, info);
    }
    set_pending(s, ex, uncatchable);
    return kHostAbort;
}

const void* host_call(IM3Runtime rt, IM3ImportContext ic, uint64_t* sp, void*) {
    Store* s = (Store*)m3_GetUserData(rt);
    JSContext* ctx = s->ctx;
    HostFn* h = (HostFn*)ic->userdata;
    IM3FuncType t = ic->function->funcType;
    unsigned na = t->numArgs, nr = t->numRets;
    for (unsigned i = 0; i < na; i++)
        if (!js_type_ok(arg_type(t, i))) {
            JS_ThrowTypeError(ctx, "type incompatibility when transforming from/to JS");
            return host_threw(s);
        }
    for (unsigned i = 0; i < nr; i++)
        if (!js_type_ok(ret_type(t, i))) {
            JS_ThrowTypeError(ctx, "type incompatibility when transforming from/to JS");
            return host_threw(s);
        }
    std::vector<JSValue> args(na);
    for (unsigned i = 0; i < na; i++) {
        args[i] = js_value(s, arg_type(t, i), sp[nr + i]);
        if (JS_IsException(args[i])) {
            for (unsigned j = 0; j < i; j++) JS_FreeValue(ctx, args[j]);
            return host_threw(s);
        }
    }
    JSValue r = JS_Call(ctx, h->fn, JS_UNDEFINED, (int)na, args.data());
    for (auto& a : args) JS_FreeValue(ctx, a);
    if (JS_IsException(r)) return host_threw(s);
    if (nr == 1) {
        uint64_t v = 0;
        bool ok = js_slot(s, ret_type(t, 0), r, &v);
        JS_FreeValue(ctx, r);
        if (!ok) return host_threw(s);
        sp[0] = v;
    } else if (nr > 1) {
        JSValue hargs[2] = {r, JS_NewUint32(ctx, nr)};
        JSValue arr = call_helper(s, H_RESULTS, 2, hargs);
        JS_FreeValue(ctx, r);
        if (JS_IsException(arr)) return host_threw(s);
        std::vector<uint64_t> out(nr, 0);
        for (unsigned i = 0; i < nr; i++) {
            JSValue v = JS_GetPropertyUint32(ctx, arr, i);
            bool ok = js_slot(s, ret_type(t, i), v, &out[i]);
            JS_FreeValue(ctx, v);
            if (!ok) {
                JS_FreeValue(ctx, arr);
                return host_threw(s);
            }
        }
        JS_FreeValue(ctx, arr);
        for (unsigned i = 0; i < nr; i++) sp[i] = out[i];
    } else {
        JS_FreeValue(ctx, r);
    }
    return m3Err_none;
}

// ── Memories ──

// After a memory grew (wasm3's m3_MemoryGrown, and Memory.grow): its buffer
// is detached, and a shared memory's SharedArrayBuffers follow its bytes.
void memory_grown(IM3Runtime rt, IM3Memory m) {
    Store* s = (Store*)m3_GetUserData(rt);
    if (!s) return;
    auto it = s->buffers.find(m);
    if (it != s->buffers.end()) {
        if (!m->isShared) JS_DetachArrayBuffer(s->ctx, it->second);
        JS_FreeValue(s->ctx, it->second);
        s->buffers.erase(it);
    }
    if (m->isShared) {
        auto range = s->shared.equal_range(m);
        for (auto i = range.first; i != range.second; ++i)
            JS_SetArrayBufferData(s->ctx, i->second, m3MemData(m->mallocated));
    }
}

// ── Loading ──

// The exports of a loaded module, as [name, kind, id, ...].
JSValue exports_of(Store* s, IM3Module mod) {
    JSContext* ctx = s->ctx;
    JSValue arr = JS_NewArray(ctx);
    uint32_t k = 0;
    for (uint32_t i = 0; i < mod->numExports; i++) {
        const M3Export& e = mod->exports[i];
        uint32_t id = 0;
        switch (e.kind) {
        case d_externalKind_function:
            if (e.index < mod->numFunctions) id = func_id(s, &mod->functions[e.index]);
            break;
        case d_externalKind_table:
            if (e.index < mod->numTables) id = id_of(s->tables, s->table_ids, mod->tables[e.index]);
            break;
        case d_externalKind_memory:
            if (e.index < mod->numMemories) id = id_of(s->mems, s->mem_ids, mod->memories[e.index]);
            break;
        case d_externalKind_global:
            if (e.index < mod->numGlobals) id = id_of(s->globals, s->global_ids, canon(&mod->globals[e.index]));
            break;
        case d_externalKind_tag:
            if (e.index < mod->numTags) id = tag_id(s, &mod->tags[e.index]);
            break;
        }
        JS_SetPropertyUint32(ctx, arr, k++, JS_NewStringLen(ctx, e.name, e.nameLength));
        JS_SetPropertyUint32(ctx, arr, k++, JS_NewInt32(ctx, e.kind));
        JS_SetPropertyUint32(ctx, arr, k++, JS_NewUint32(ctx, id));
    }
    return arr;
}

// [kind, message] for an instantiation that failed: 1 RuntimeError, 2 RangeError.
JSValue load_error(JSContext* ctx, int kind, const std::string& msg) {
    JSValue arr = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, arr, 0, JS_NewInt32(ctx, kind));
    JS_SetPropertyUint32(ctx, arr, 1, JS_NewStringLen(ctx, msg.data(), msg.size()));
    return arr;
}

// Why loading failed, in V8's words: the first active data segment that
// was not copied is the one out of bounds.
JSValue why_load_failed(Store* s, IM3Module mod, M3Result r) {
    JSContext* ctx = s->ctx;
    if (!strcmp(r, "data segment out of bounds")) {
        for (uint32_t i = 0; i < mod->numDataSegments; i++) {
            M3DataSegment* seg = &mod->dataSegments[i];
            if (seg->isPassive || seg->dropped || seg->memoryRegion >= mod->numMemories) continue;
            IM3Memory mem = mod->memories[seg->memoryRegion];
            uint64_t off = 0;
            bytes_t start = seg->initExpr;
            if (mem->isMemory64) {
                EvaluateExpression(mod, &off, c_m3Type_i64, &start, seg->initExpr + seg->initExprSize);
            } else {
                uint32_t o32 = 0;
                EvaluateExpression(mod, &o32, c_m3Type_i32, &start, seg->initExpr + seg->initExprSize);
                off = o32;
            }
            char buf[160];
            snprintf(buf, sizeof buf, "data segment %u is out of bounds (offset %llu, length %u, memory size %llu)", i,
                     (unsigned long long)off, seg->size,
                     (unsigned long long)(mem->mallocated ? mem->mallocated->length : 0));
            return load_error(ctx, 1, buf);
        }
        return load_error(ctx, 1, "data segment is out of bounds");
    }
    if (r == m3Err_mallocFailed || r == m3Err_memoryLimitExceeded || r == m3Err_wasmMemoryOverflow ||
        !strcmp(r, "linear memory limitation exceeded"))
        return load_error(ctx, 2, "Out of memory: Cannot allocate Wasm memory for new instance");
    if (!strcmp(r, "out of bounds table access") || r == m3Err_trapTableOutOfBounds ||
        r == m3Err_trapTableIndexOutOfRange || r == m3Err_tableLimitExceeded)
        return load_error(ctx, 1, "table index is out of bounds");
    return load_error(ctx, 1, trap_message(r));
}

// Loads a parsed module into the run's runtime. A host import is bound to its
// JS function even when loading failed: a table may hold it by then.
M3Result load(Store* s, IM3Module mod, std::vector<std::pair<IM3Function, JSValue>>& hosts) {
    M3Result r = m3_LoadModule(s->rt, mod);
    for (auto& h : hosts) {
        auto fn = std::make_unique<HostFn>();
        fn->fn = h.second;
        if (mod->memory0) CompileRawFunction(mod, h.first, (const void*)host_call, fn.get());
        s->hosts.push_back(std::move(fn));
    }
    hosts.clear();
    return r;
}

// The start function, if the module has one: undefined, or the exception.
JSValue run_start(Store* s, IM3Module mod) {
    if (mod->startFunction < 0) return JS_UNDEFINED;
    IM3Function f = &mod->functions[mod->startFunction];
    mod->startFunction = -1;   // run once, whatever happens
    M3Result r = run(s, f, 0, nullptr);
    return r ? throw_result(s, r) : JS_UNDEFINED;
}

// ── The natives ──

WA_FN(n_wasm_init) {
    JSRuntime* jrt = JS_GetRuntime(ctx);
    if (g_stores.count(jrt)) return JS_UNDEFINED;
    auto s = std::make_unique<Store>();
    s->ctx = ctx;
    static const char* names[H_COUNT] = {"toBigInt", "externId", "externValue", "funcId", "funcValue",
                                         "results", "thrown", "exception", "trap"};
    for (int i = 0; i < H_COUNT; i++) {
        s->helper[i] = JS_GetPropertyStr(ctx, ARG(0), names[i]);
        if (!JS_IsFunction(ctx, s->helper[i])) {
            for (int j = 0; j <= i; j++) JS_FreeValue(ctx, s->helper[j]);
            return JS_ThrowTypeError(ctx, "wasmInit: helper %s is missing", names[i]);
        }
    }
    s->env = m3_NewEnvironment();
    s->rt = s->env ? m3_NewRuntime(s->env, 1 << 20, s.get()) : nullptr;
    if (!s->rt) {
        for (auto& h : s->helper) JS_FreeValue(ctx, h);
        if (s->env) m3_FreeEnvironment(s->env);
        return JS_ThrowRangeError(ctx, "WebAssembly: out of memory");
    }
#ifdef OC_SWITCH
    m3_SetResourceLimit(s->rt, c_m3Limit_MemoryBytes, (uint64_t)1 << 30);
#else
    m3_SetResourceLimit(s->rt, c_m3Limit_MemoryBytes, (uint64_t)0x7fff0000);
#endif
    m3_MemoryGrown = memory_grown;
    m3_NewTag(s->rt, &s->js_tag, "v(R)");
    g_stores[jrt] = s.release();
    return JS_UNDEFINED;
}

// wasmCompile(bytes, keep): parse, then validate each body (wasm3 does that
// when it first compiles one, which here would be too late).
WA_FN(n_wasm_compile) {
    STORE();
    const uint8_t* p = nullptr;
    size_t n = 0;
    if (!get_bytes(ctx, ARG(0), &p, &n)) return JS_ThrowTypeError(ctx, "wasmCompile: bytes expected");
    bool keep = JS_ToBool(ctx, ARG(1));
    auto bytes = std::make_unique<std::vector<uint8_t>>(p, p + n);
    IM3Module mod = nullptr;
    M3Result r = m3_ParseModule(s->env, &mod, bytes->data(), (uint32_t)bytes->size());
    std::string err;
    if (r) {
        err = r;
    } else {
        mod->runtime = s->rt;   // the validator's scratch is the runtime's
        for (uint32_t i = mod->numFuncImports; i < mod->numFunctions; i++) {
            r = ValidateFunction(&mod->functions[i]);
            if (r) {
                err = "Compiling function #" + std::to_string(i) + " failed: " + r;
                break;
            }
        }
        mod->runtime = nullptr;
    }
    if (!err.empty()) {
        if (mod) m3_FreeModule(mod);
        return JS_NewStringLen(ctx, err.data(), err.size());
    }
    if (!keep) {
        m3_FreeModule(mod);
        return JS_TRUE;
    }
    s->modules.push_back({std::move(bytes), mod});
    return JS_NewUint32(ctx, (uint32_t)s->modules.size() - 1);
}

// The n-th import of a kind in a parsed module.
template <class T, class F>
T* nth_import(T* items, uint32_t count, uint32_t n, F imported) {
    for (uint32_t i = 0; i < count; i++)
        if (imported(items[i])) {
            if (n == 0) return &items[i];
            n--;
        }
    return nullptr;
}

WA_FN(n_wasm_import_ok) {
    STORE();
    uint32_t m = 0, kind = 0, n = 0;
    if (JS_ToUint32(ctx, &m, ARG(0)) || JS_ToUint32(ctx, &kind, ARG(1)) || JS_ToUint32(ctx, &n, ARG(2)))
        return JS_EXCEPTION;
    if (m >= s->modules.size()) return JS_ThrowRangeError(ctx, "no such module");
    IM3Module mod = s->modules[m].parsed;
    if (kind == d_externalKind_function) {
        IM3Function target = lookup(ctx, s->funcs, ARG(3));
        if (n >= mod->numFuncImports || !target) return JS_NewInt32(ctx, 1);
        return JS_NewInt32(ctx, mod->functions[n].funcType == target->funcType ? 0 : 1);
    }
    if (kind == d_externalKind_global) {
        IM3Global target = canon(lookup(ctx, s->globals, ARG(3)));
        M3Global* g = nth_import(mod->globals, mod->numGlobals, n, [](M3Global& x) { return x.imported; });
        if (!g || !target) return JS_NewInt32(ctx, 1);
        if (g->isMutable != target->isMutable) return JS_NewInt32(ctx, 2);
        return JS_NewInt32(ctx, g->type == target->type ? 0 : 1);
    }
    if (kind == d_externalKind_tag) {
        IM3Tag target = canon(lookup(ctx, s->tags, ARG(3)));
        M3Tag* t = nth_import(mod->tags, mod->numTags, n, [](M3Tag& x) { return x.imported; });
        if (!t || !target) return JS_NewInt32(ctx, 1);
        return JS_NewInt32(ctx, t->type == target->type ? 0 : 1);
    }
    return JS_NewInt32(ctx, 1);
}

// An import function's names, which it no longer needs: its name can be the
// import's field name, which goes with them.
void forget_import(IM3Function f) {
    for (int i = 0; i < f->numNames; i++)
        if (f->names[i] == f->import.fieldUtf8) f->names[i] = nullptr;
    FreeImportInfo(&f->import);
}

// Each object JS gave for an import, by kind, in the order of the module's imports.
bool js_list(JSContext* ctx, JSValueConst arr, std::vector<JSValue>& out) {
    if (JS_IsUndefined(arr)) return true;
    JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
    uint32_t len = 0;
    JS_ToUint32(ctx, &len, lv);
    JS_FreeValue(ctx, lv);
    for (uint32_t i = 0; i < len; i++) out.push_back(JS_GetPropertyUint32(ctx, arr, i));
    return true;
}

WA_FN(n_wasm_instantiate) {
    STORE();
    uint32_t m = 0;
    if (JS_ToUint32(ctx, &m, ARG(0))) return JS_EXCEPTION;
    if (m >= s->modules.size()) return JS_ThrowRangeError(ctx, "no such module");
    std::vector<JSValue> lists[5];
    for (int k = 0; k < 5; k++) js_list(ctx, ARG(k + 1), lists[k]);
    auto free_lists = [&] {
        for (auto& l : lists)
            for (auto& v : l) JS_FreeValue(ctx, v);
    };

    // A module of its own for this instance, from the same bytes.
    const std::vector<uint8_t>& b = *s->modules[m].bytes;
    auto bytes = std::make_unique<std::vector<uint8_t>>(b);
    IM3Module mod = nullptr;
    M3Result r = m3_ParseModule(s->env, &mod, bytes->data(), (uint32_t)bytes->size());
    if (r) {
        free_lists();
        return load_error(ctx, 1, r);
    }
    s->loaded.push_back(std::move(bytes));

    std::vector<std::pair<IM3Function, JSValue>> hosts;
    std::string bad;
    // functions: the imports come first
    for (uint32_t i = 0; i < mod->numFuncImports && bad.empty(); i++) {
        IM3Function f = &mod->functions[i];
        JSValue v = i < lists[0].size() ? lists[0][i] : JS_UNDEFINED;
        if (JS_IsFunction(ctx, v)) {
            hosts.emplace_back(f, JS_DupValue(ctx, v));
        } else {
            IM3Function target = lookup(ctx, s->funcs, v);
            if (!target || target->funcType != f->funcType) bad = "imported function does not match the expected type";
            else f->resolved = target;
        }
        forget_import(f);
    }
    uint32_t k = 0;
    for (uint32_t i = 0; i < mod->numMemories && bad.empty(); i++) {
        IM3Memory mem = mod->memories[i];
        if (!mem->imported || mem->owner != mod) continue;
        IM3Memory target = k < lists[1].size() ? lookup(ctx, s->mems, lists[1][k]) : nullptr;
        k++;
        if (!target) {
            bad = "memory import must be a WebAssembly.Memory object";
            break;
        }
        FreeMemoryBlock(mem);
        FreeImportInfo(&mem->import);
        m3_Free(mem);
        mod->memories[i] = target;
    }
    k = 0;
    for (uint32_t i = 0; i < mod->numTables && bad.empty(); i++) {
        IM3Table t = mod->tables[i];
        if (!t->imported || t->owner != mod) continue;
        IM3Table target = k < lists[2].size() ? lookup(ctx, s->tables, lists[2][k]) : nullptr;
        k++;
        if (!target) {
            bad = "table import requires a WebAssembly.Table";
            break;
        }
        m3_Free(t->elements);
        FreeImportInfo(&t->import);
        m3_Free(t);
        mod->tables[i] = target;
    }
    k = 0;
    for (uint32_t i = 0; i < mod->numGlobals && bad.empty(); i++) {
        IM3Global g = &mod->globals[i];
        if (!g->imported) continue;
        IM3Global target = k < lists[3].size() ? canon(lookup(ctx, s->globals, lists[3][k])) : nullptr;
        k++;
        if (!target) {
            bad = "global import must be a WebAssembly.Global object";
            break;
        }
        g->resolved = target;
        FreeImportInfo(&g->import);
    }
    k = 0;
    for (uint32_t i = 0; i < mod->numTags && bad.empty(); i++) {
        IM3Tag t = &mod->tags[i];
        if (!t->imported) continue;
        IM3Tag target = k < lists[4].size() ? canon(lookup(ctx, s->tags, lists[4][k])) : nullptr;
        k++;
        if (!target) {
            bad = "tag import requires a WebAssembly.Tag";
            break;
        }
        t->resolved = target;
        FreeImportInfo(&t->import);
    }
    free_lists();
    if (!bad.empty()) {
        // checked in JS first: only a store out of step with it gets here
        for (auto& h : hosts) JS_FreeValue(ctx, h.second);
        m3_FreeModule(mod);
        return JS_ThrowInternalError(ctx, "WebAssembly link: %s", bad.c_str());
    }
    r = load(s, mod, hosts);
    if (r) return why_load_failed(s, mod, r);
    JSValue e = run_start(s, mod);
    if (JS_IsException(e)) return e;
    return exports_of(s, mod);
}

WA_FN(n_wasm_holder) {
    STORE();
    const uint8_t* p = nullptr;
    size_t n = 0;
    if (!get_bytes(ctx, ARG(0), &p, &n)) return JS_ThrowTypeError(ctx, "wasmHolder: bytes expected");
    auto bytes = std::make_unique<std::vector<uint8_t>>(p, p + n);
    IM3Module mod = nullptr;
    M3Result r = m3_ParseModule(s->env, &mod, bytes->data(), (uint32_t)bytes->size());
    if (r) return load_error(ctx, 1, r);
    s->loaded.push_back(std::move(bytes));
    std::vector<std::pair<IM3Function, JSValue>> none;
    r = load(s, mod, none);
    if (r) return why_load_failed(s, mod, r);
    return exports_of(s, mod);
}

WA_FN(n_wasm_function) {
    STORE();
    IM3Function f = lookup(ctx, s->funcs, ARG(0));
    if (!f) return JS_ThrowRangeError(ctx, "no such function");
    JSValue data = JS_DupValue(ctx, ARG(0));
    JSValue fn = JS_NewCFunctionData(ctx, export_call, f->funcType->numArgs, 0, 1, &data);
    JS_FreeValue(ctx, data);
    if (JS_IsException(fn)) return fn;
    long idx = f->module ? (long)(f - f->module->functions) : 0;
    std::string name = std::to_string(idx);
    JS_DefinePropertyValueStr(ctx, fn, "name", JS_NewString(ctx, name.c_str()), JS_PROP_CONFIGURABLE);
    return fn;
}

// ── Memory ──

WA_FN(n_wasm_memory_buffer) {
    STORE();
    IM3Memory m = lookup(ctx, s->mems, ARG(0));
    if (!m || !m->mallocated) return JS_ThrowRangeError(ctx, "no such memory");
    auto it = s->buffers.find(m);
    if (it != s->buffers.end()) return JS_DupValue(ctx, it->second);
    size_t len = m->mallocated->length;
    if (len > 0x7fffffff) return JS_ThrowRangeError(ctx, "WebAssembly.Memory.buffer: the memory is too large for an ArrayBuffer");
    JSValue ab = JS_NewArrayBuffer(ctx, m3MemData(m->mallocated), len, nullptr, nullptr, m->isShared);
    if (JS_IsException(ab)) return ab;
    JS_SetArrayBufferWasmMemory(ctx, ab);
    s->buffers.emplace(m, JS_DupValue(ctx, ab));
    if (m->isShared) s->shared.emplace(m, JS_DupValue(ctx, ab));
    return ab;
}

// wasmMemoryGrow(id, delta): the old size in pages; -1 past the maximum, -2
// if there is no memory for it.
WA_FN(n_wasm_memory_grow) {
    STORE();
    IM3Memory m = lookup(ctx, s->mems, ARG(0));
    double d = 0;
    if (!m || JS_ToFloat64(ctx, &d, ARG(1))) return JS_ThrowRangeError(ctx, "no such memory");
    uint64_t old = m->numPages, delta = (uint64_t)d;
    if (m->hasMax && delta > m->maxPages - old) return JS_NewInt32(ctx, -1);
    uint64_t limit = m->isMemory64 ? ((uint64_t)1 << 48) : 65536;
    if (delta > limit - old) return JS_NewInt32(ctx, -2);
    if (ResizeMemory(s->rt, m, old + delta)) return JS_NewInt32(ctx, -2);
    memory_grown(s->rt, m);
    return JS_NewFloat64(ctx, (double)old);
}

// wasmMemoryInfo(id): [pages, maximum or -1, shared, memory64]
WA_FN(n_wasm_memory_info) {
    STORE();
    IM3Memory m = lookup(ctx, s->mems, ARG(0));
    if (!m) return JS_ThrowRangeError(ctx, "no such memory");
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewFloat64(ctx, (double)m->numPages));
    JS_SetPropertyUint32(ctx, a, 1, JS_NewFloat64(ctx, m->hasMax ? (double)m->maxPages : -1));
    JS_SetPropertyUint32(ctx, a, 2, JS_NewBool(ctx, m->isShared));
    JS_SetPropertyUint32(ctx, a, 3, JS_NewBool(ctx, m->isMemory64));
    return a;
}

// ── Tables ──

WA_FN(n_wasm_table_get) {
    STORE();
    IM3Table t = lookup(ctx, s->tables, ARG(0));
    uint32_t i = 0;
    if (!t || JS_ToUint32(ctx, &i, ARG(1))) return JS_ThrowRangeError(ctx, "no such table");
    if (i >= t->size) return JS_NULL;
    return raw_value(s, BaseTypeOf(t->type), (uint64_t)(uintptr_t)t->elements[i]);
}

WA_FN(n_wasm_table_set) {
    STORE();
    IM3Table t = lookup(ctx, s->tables, ARG(0));
    uint32_t i = 0;
    if (!t || JS_ToUint32(ctx, &i, ARG(1))) return JS_ThrowRangeError(ctx, "no such table");
    if (i >= t->size) return JS_FALSE;
    uint64_t v = 0;
    if (!raw_slot(s, BaseTypeOf(t->type), ARG(2), &v)) return JS_EXCEPTION;
    t->elements[i] = (void*)(uintptr_t)v;
    return JS_TRUE;
}

// wasmTableGrow(id, delta, value): the old length, or -1.
WA_FN(n_wasm_table_grow) {
    STORE();
    IM3Table t = lookup(ctx, s->tables, ARG(0));
    double d = 0;
    if (!t || JS_ToFloat64(ctx, &d, ARG(1))) return JS_ThrowRangeError(ctx, "no such table");
    uint64_t v = 0;
    if (!raw_slot(s, BaseTypeOf(t->type), ARG(2), &v)) return JS_EXCEPTION;
    uint32_t old = t->size;
    uint64_t max = t->hasMax ? t->maxSize : 10000000;   // V8's limit on a table
    if (max > 10000000) max = 10000000;
    if (d < 0 || d > (double)(max - old)) return JS_NewInt32(ctx, -1);
    uint32_t size = old + (uint32_t)d;
    if (size != old) {
        void** el = m3_ReallocArray(void*, t->elements, size, old);
        if (!el) return JS_NewInt32(ctx, -1);
        s->rt->tableElementsUsed += size - old;
        t->elements = el;
        t->size = size;
        for (uint32_t i = old; i < size; i++) t->elements[i] = (void*)(uintptr_t)v;
    }
    return JS_NewUint32(ctx, old);
}

// wasmTableInfo(id): [element type code, length, maximum or -1]
WA_FN(n_wasm_table_info) {
    STORE();
    IM3Table t = lookup(ctx, s->tables, ARG(0));
    if (!t) return JS_ThrowRangeError(ctx, "no such table");
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewInt32(ctx, type_code(t->type)));
    JS_SetPropertyUint32(ctx, a, 1, JS_NewUint32(ctx, t->size));
    JS_SetPropertyUint32(ctx, a, 2, JS_NewFloat64(ctx, t->hasMax ? (double)t->maxSize : -1));
    return a;
}

// ── Globals ──

uint64_t global_slot(IM3Global g) {
    switch (BaseTypeOf(g->type)) {
    case c_m3Type_i32: return (uint32_t)g->i32Value;
    case c_m3Type_f32: {
        uint32_t u;
        memcpy(&u, &g->f32Value, 4);
        return u;
    }
    case c_m3Type_funcref:
    case c_m3Type_externref:
    case c_m3Type_exnref: return (uint64_t)(uintptr_t)g->refValue;
    default: return (uint64_t)g->i64Value;
    }
}

WA_FN(n_wasm_global_get) {
    STORE();
    IM3Global g = canon(lookup(ctx, s->globals, ARG(0)));
    if (!g) return JS_ThrowRangeError(ctx, "no such global");
    uint8_t base = BaseTypeOf(g->type);
    if (!js_type_ok(base)) return JS_ThrowTypeError(ctx, "invalid type %s", base == c_m3Type_exnref ? "exnref" : "v128");
    return raw_value(s, base, global_slot(g));
}

WA_FN(n_wasm_global_set) {
    STORE();
    IM3Global g = canon(lookup(ctx, s->globals, ARG(0)));
    if (!g) return JS_ThrowRangeError(ctx, "no such global");
    uint8_t base = BaseTypeOf(g->type);
    uint64_t v = 0;
    if (!raw_slot(s, base, ARG(1), &v)) return JS_EXCEPTION;
    switch (base) {
    case c_m3Type_i32: g->i32Value = (int32_t)(uint32_t)v; break;
    case c_m3Type_f32: memcpy(&g->f32Value, &v, 4); break;
    case c_m3Type_funcref:
    case c_m3Type_externref: g->refValue = (void*)(uintptr_t)v; break;
    default: g->i64Value = (int64_t)v; break;
    }
    return JS_UNDEFINED;
}

// wasmGlobalInfo(id): [value type code, mutable]
WA_FN(n_wasm_global_info) {
    STORE();
    IM3Global g = canon(lookup(ctx, s->globals, ARG(0)));
    if (!g) return JS_ThrowRangeError(ctx, "no such global");
    JSValue a = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, a, 0, JS_NewInt32(ctx, type_code(g->type)));
    JS_SetPropertyUint32(ctx, a, 1, JS_NewBool(ctx, g->isMutable));
    return a;
}

// ── Tags ──

// wasmTagInfo(id): its parameters' type codes
WA_FN(n_wasm_tag_info) {
    STORE();
    IM3Tag t = canon(lookup(ctx, s->tags, ARG(0)));
    if (!t) return JS_ThrowRangeError(ctx, "no such tag");
    JSValue a = JS_NewArray(ctx);
    for (uint32_t i = 0; i < t->type->numArgs; i++)
        JS_SetPropertyUint32(ctx, a, i, JS_NewInt32(ctx, type_code(t->type->types[t->type->numRets + i])));
    return a;
}

WA_FN(n_wasm_js_tag) {
    STORE();
    return JS_NewUint32(ctx, tag_id(s, s->js_tag));
}

struct Method {
    const char* name;
    int len;
    JSCFunction* fn;
};
const Method kFunctions[] = {
    {"wasmInit", 1, n_wasm_init},          {"wasmCompile", 2, n_wasm_compile},
    {"wasmImportOk", 4, n_wasm_import_ok}, {"wasmInstantiate", 6, n_wasm_instantiate},
    {"wasmHolder", 1, n_wasm_holder},      {"wasmFunction", 1, n_wasm_function},
    {"wasmMemoryBuffer", 1, n_wasm_memory_buffer}, {"wasmMemoryGrow", 2, n_wasm_memory_grow},
    {"wasmMemoryInfo", 1, n_wasm_memory_info},     {"wasmTableGet", 2, n_wasm_table_get},
    {"wasmTableSet", 3, n_wasm_table_set}, {"wasmTableGrow", 3, n_wasm_table_grow},
    {"wasmTableInfo", 1, n_wasm_table_info},       {"wasmGlobalGet", 1, n_wasm_global_get},
    {"wasmGlobalSet", 2, n_wasm_global_set},       {"wasmGlobalInfo", 1, n_wasm_global_info},
    {"wasmTagInfo", 1, n_wasm_tag_info},   {"wasmJSTag", 0, n_wasm_js_tag},
};

}  // namespace

// Adds WebAssembly's natives (the list at the top of this file) to `nx`.
void register_wasm(JSContext* ctx, JSValue nx) {
    for (auto& f : kFunctions) JS_SetPropertyStr(ctx, nx, f.name, JS_NewCFunction(ctx, f.fn, f.name, f.len));
}

// The end of a node run: its instances, memories and the rest go, before the
// context does.
void wasm_release(JSContext* ctx) {
    auto it = g_stores.find(JS_GetRuntime(ctx));
    if (it == g_stores.end()) return;
    std::unique_ptr<Store> s(it->second);
    g_stores.erase(it);
    for (auto& h : s->helper) JS_FreeValue(ctx, h);
    for (auto& h : s->hosts) JS_FreeValue(ctx, h->fn);
    for (auto& b : s->buffers) {
        if (!b.first->isShared) JS_DetachArrayBuffer(ctx, b.second);
        JS_FreeValue(ctx, b.second);
    }
    for (auto& b : s->shared) JS_FreeValue(ctx, b.second);
    if (s->has_pending) JS_FreeValue(ctx, s->pending);
    m3_FreeRuntime(s->rt);
    for (auto& m : s->modules) m3_FreeModule(m.parsed);
    m3_FreeEnvironment(s->env);
}

}  // namespace oc::nxsh

// wasm3 asks here at each call and each turn of a loop whether to go on.
extern "C" M3Result m3_Yield(void) {
    if (++oc::nxsh::g_ticks & 0x3ff) return m3Err_none;
    // node's WebAssembly, or a WASI program (python3).
    return oc::nxsh::js_wasm_should_stop() || oc::nxsh::wasi_should_stop() ? oc::nxsh::kInterrupted : m3Err_none;
}
