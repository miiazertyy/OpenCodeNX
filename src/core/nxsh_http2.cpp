// nghttp2 sessions for node's http2.
//
// A thin layer: one object per nghttp2_session, whose frame and stream
// callbacks call methods of a JS object. Everything else Node's
// src/node_http2.cc does (streams, write queues, pings, settings, the JS
// callbacks Node's lib/internal/http2/core.js sets) is done in JS by
// romfs/js/node/internal_http2_binding.js, on top of this.
//
// nx.h2Session(type, options, callbacks) makes a session. options is an
// array: [peerMaxConcurrentStreams, paddingStrategy, maxDeflateDynamicTableSize,
// maxReservedRemoteStreams, maxSendHeaderBlockLength, maxSettings,
// strictFieldWhitespace, streamResetBurst, streamResetRate], -1 for unset.
// Headers go in as Node passes them to C++: a string of
// "name\0value\0<flags byte>" entries, and their count.

#include <nghttp2/nghttp2.h>

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "../third_party/quickjs/quickjs.h"

namespace oc::nxsh {

namespace {

struct H2 {
    nghttp2_session* s = nullptr;
    JSContext* ctx = nullptr;
    JSValue cb = JS_UNDEFINED;   // the JS object whose methods are the callbacks
    JSValue exc = JS_UNDEFINED;  // the first exception a callback threw
    bool has_exc = false;
    bool exiting = false;        // that exception is process.exit's: no more JS
    int padding = 0;             // 0 none, 1 aligned, 2 max (Node's PADDING_STRATEGY_*)
    size_t mem = 0;              // bytes nghttp2 holds now
};

JSClassID g_h2_class_id = 0;
std::once_flag g_h2_class_once;

// ── memory nghttp2 allocates, counted for maxSessionMemory ──

constexpr size_t kHdr = 16;

void* h2_malloc(size_t n, void* ud) {
    char* p = (char*)std::malloc(n + kHdr);
    if (!p) return nullptr;
    *(size_t*)p = n;
    ((H2*)ud)->mem += n;
    return p + kHdr;
}

void h2_free(void* ptr, void* ud) {
    if (!ptr) return;
    char* p = (char*)ptr - kHdr;
    ((H2*)ud)->mem -= *(size_t*)p;
    std::free(p);
}

void* h2_calloc(size_t n, size_t size, void* ud) {
    if (size && n > (SIZE_MAX - kHdr) / size) return nullptr;
    void* p = h2_malloc(n * size, ud);
    if (p) std::memset(p, 0, n * size);
    return p;
}

void* h2_realloc(void* ptr, size_t n, void* ud) {
    if (!ptr) return h2_malloc(n, ud);
    char* p = (char*)ptr - kHdr;
    size_t old = *(size_t*)p;
    char* q = (char*)std::realloc(p, n + kHdr);
    if (!q) return nullptr;
    *(size_t*)q = n;
    ((H2*)ud)->mem += n;
    ((H2*)ud)->mem -= old;
    return q + kHdr;
}

// ── strings: header names and values are bytes, shown to JS as Latin-1 ──

JSValue latin1_str(JSContext* ctx, const uint8_t* p, size_t n) {
    bool ascii = true;
    for (size_t i = 0; i < n && ascii; i++) ascii = p[i] < 0x80;
    if (ascii) return JS_NewStringLen(ctx, (const char*)p, n);
    std::string u;
    u.reserve(n * 2);
    for (size_t i = 0; i < n; i++) {
        uint8_t c = p[i];
        if (c < 0x80) {
            u += (char)c;
        } else {
            u += (char)(0xC0 | (c >> 6));
            u += (char)(0x80 | (c & 0x3F));
        }
    }
    return JS_NewStringLen(ctx, u.data(), u.size());
}

JSValue rcbuf_str(JSContext* ctx, nghttp2_rcbuf* b) {
    nghttp2_vec v = nghttp2_rcbuf_get_buf(b);
    return latin1_str(ctx, v.base, v.len);
}

// A JS string's code units, each cut to a byte, as V8's WriteOneByte does.
bool latin1_bytes(JSContext* ctx, JSValueConst v, std::string& out) {
    size_t n = 0;
    const char* s = JS_ToCStringLen(ctx, &n, v);
    if (!s) return false;
    out.clear();
    out.reserve(n);
    const uint8_t* p = (const uint8_t*)s;
    const uint8_t* e = p + n;
    while (p < e) {
        uint32_t c = *p;
        int extra = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
        if (extra) c &= (0x3F >> extra);
        p++;
        for (int i = 0; i < extra && p < e; i++, p++) c = (c << 6) | (*p & 0x3F);
        if (c >= 0x10000) {  // a pair of UTF-16 units: the low one comes second
            uint32_t lo = 0xDC00 + ((c - 0x10000) & 0x3FF);
            out += (char)(uint8_t)(0xD800 + ((c - 0x10000) >> 10));
            out += (char)(uint8_t)lo;
        } else {
            out += (char)(uint8_t)c;
        }
    }
    JS_FreeCString(ctx, s);
    return true;
}

bool bytes_of(JSContext* ctx, JSValueConst v, std::string& out) {
    size_t n = 0;
    uint8_t* p = JS_GetArrayBuffer(ctx, &n, v);
    if (p) {
        out.assign((const char*)p, n);
        return true;
    }
    JS_FreeValue(ctx, JS_GetException(ctx));
    size_t off = 0, len = 0, el = 0;
    JSValue buf = JS_GetTypedArrayBuffer(ctx, v, &off, &len, &el);
    if (JS_IsException(buf)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return false;
    }
    p = JS_GetArrayBuffer(ctx, &n, buf);
    JS_FreeValue(ctx, buf);
    if (!p || off + len > n) return false;
    out.assign((const char*)p + off, len);
    return true;
}

JSValue u8(JSContext* ctx, const uint8_t* p, size_t n) {
    JSValue ab = JS_NewArrayBufferCopy(ctx, p, n);
    if (JS_IsException(ab)) return ab;
    JSValue args[3] = {ab, JS_UNDEFINED, JS_UNDEFINED};   // the constructor reads all three
    JSValue r = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return r;
}

// Node's NgHeaders: "name\0value\0<flags>" entries.
struct Nva {
    std::string buf;
    std::vector<nghttp2_nv> nv;
    bool parse(JSContext* ctx, JSValueConst str, JSValueConst count) {
        uint32_t n = 0;
        if (JS_ToUint32(ctx, &n, count) < 0 || !latin1_bytes(ctx, str, buf)) return false;
        if (n == 0) return true;
        nv.reserve(n);
        size_t i = 0;
        while (i < buf.size()) {
            if (nv.size() >= n) {  // more entries than said: one empty header, as Node does
                static uint8_t zero = 0;
                nv.assign(1, nghttp2_nv{&zero, &zero, 1, 1, 0});
                return true;
            }
            size_t a = buf.find('\0', i);
            if (a == std::string::npos) break;
            size_t b = buf.find('\0', a + 1);
            if (b == std::string::npos) break;
            uint8_t flags = b + 1 < buf.size() ? (uint8_t)buf[b + 1] : 0;
            nv.push_back(nghttp2_nv{(uint8_t*)&buf[i], (uint8_t*)&buf[a + 1], a - i, b - a - 1, flags});
            i = b + 2;
        }
        return true;
    }
};

H2* get_h2(JSContext* ctx, JSValueConst v) {
    H2* h = (H2*)JS_GetOpaque2(ctx, v, g_h2_class_id);
    if (h && !h->s) {
        JS_ThrowTypeError(ctx, "the HTTP/2 session is gone");
        return nullptr;
    }
    return h;
}

// Calls callbacks[name](...args). A throw is kept, to be thrown again when
// the recv() or send() that led here returns; the callback then answers
// `fail`. The args are freed.
int call(H2* h, const char* name, int argc, JSValue* argv, int fail = 0, JSValue* out = nullptr) {
    JSContext* ctx = h->ctx;
    if (h->exiting) {
        for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
        return fail;
    }
    JSValue f = JS_GetPropertyStr(ctx, h->cb, name);
    JSValue r = JS_IsFunction(ctx, f) ? JS_Call(ctx, f, h->cb, argc, argv) : JS_UNDEFINED;
    JS_FreeValue(ctx, f);
    for (int i = 0; i < argc; i++) JS_FreeValue(ctx, argv[i]);
    if (JS_IsException(r)) {
        bool exiting = JS_IsUncatchableException(ctx);
        JSValue e = JS_GetException(ctx);
        if (exiting && h->has_exc) {   // exit wins over an error kept before it
            JS_FreeValue(ctx, h->exc);
            h->has_exc = false;
        }
        h->exiting = h->exiting || exiting;
        if (!h->has_exc) {
            h->exc = e;
            h->has_exc = true;
        } else {
            JS_FreeValue(ctx, e);
        }
        return fail;
    }
    int rc = 0;
    if (JS_IsNumber(r)) JS_ToInt32(ctx, &rc, r);
    if (out) {
        *out = r;
    } else {
        JS_FreeValue(ctx, r);
    }
    return rc;
}

JSValue rethrow(H2* h, JSValue result) {
    if (!h->has_exc) return result;
    JS_FreeValue(h->ctx, result);
    h->has_exc = false;
    JSValue e = h->exc;
    h->exc = JS_UNDEFINED;
    JS_Throw(h->ctx, e);
    if (h->exiting) JS_SetUncatchableException(h->ctx, true);
    return JS_EXCEPTION;
}

int32_t frame_id(const nghttp2_frame* f) {
    return f->hd.type == NGHTTP2_PUSH_PROMISE ? f->push_promise.promised_stream_id : f->hd.stream_id;
}

// ── nghttp2's callbacks ──

int on_begin_headers(nghttp2_session*, const nghttp2_frame* f, void* ud) {
    H2* h = (H2*)ud;
    int cat = f->hd.type == NGHTTP2_HEADERS ? (int)f->headers.cat : (int)NGHTTP2_HCAT_REQUEST;
    JSValue a[] = {JS_NewInt32(h->ctx, frame_id(f)), JS_NewInt32(h->ctx, cat), JS_NewInt32(h->ctx, f->hd.type)};
    return call(h, "beginHeaders", 3, a);
}

int on_header(nghttp2_session*, const nghttp2_frame* f, nghttp2_rcbuf* name, nghttp2_rcbuf* value, uint8_t flags,
              void* ud) {
    H2* h = (H2*)ud;
    JSValue a[] = {JS_NewInt32(h->ctx, frame_id(f)), rcbuf_str(h->ctx, name), rcbuf_str(h->ctx, value),
                   JS_NewInt32(h->ctx, flags)};
    return call(h, "header", 4, a);
}

void set_i(JSContext* ctx, JSValue o, const char* k, double v) { JS_SetPropertyStr(ctx, o, k, JS_NewFloat64(ctx, v)); }

int on_frame_recv(nghttp2_session*, const nghttp2_frame* f, void* ud) {
    H2* h = (H2*)ud;
    JSContext* ctx = h->ctx;
    JSValue o = JS_NewObject(ctx);
    set_i(ctx, o, "type", f->hd.type);
    set_i(ctx, o, "id", frame_id(f));
    set_i(ctx, o, "flags", f->hd.flags);
    set_i(ctx, o, "length", (double)f->hd.length);
    switch (f->hd.type) {
        case NGHTTP2_HEADERS:
            set_i(ctx, o, "cat", f->headers.cat);
            break;
        case NGHTTP2_PRIORITY:
            set_i(ctx, o, "parent", f->priority.pri_spec.stream_id);
            set_i(ctx, o, "weight", f->priority.pri_spec.weight);
            JS_SetPropertyStr(ctx, o, "exclusive", JS_NewBool(ctx, f->priority.pri_spec.exclusive));
            break;
        case NGHTTP2_SETTINGS: {
            JSValue iv = JS_NewArray(ctx);
            for (size_t i = 0; i < f->settings.niv; i++) {
                JS_SetPropertyUint32(ctx, iv, (uint32_t)(i * 2), JS_NewInt32(ctx, f->settings.iv[i].settings_id));
                JS_SetPropertyUint32(ctx, iv, (uint32_t)(i * 2 + 1), JS_NewUint32(ctx, f->settings.iv[i].value));
            }
            JS_SetPropertyStr(ctx, o, "settings", iv);
            break;
        }
        case NGHTTP2_GOAWAY:
            set_i(ctx, o, "errorCode", f->goaway.error_code);
            set_i(ctx, o, "lastStreamId", f->goaway.last_stream_id);
            if (f->goaway.opaque_data_len > 0)
                JS_SetPropertyStr(ctx, o, "opaqueData", u8(ctx, f->goaway.opaque_data, f->goaway.opaque_data_len));
            break;
        case NGHTTP2_PING:
            JS_SetPropertyStr(ctx, o, "payload", u8(ctx, f->ping.opaque_data, 8));
            break;
        case NGHTTP2_ALTSVC: {
            auto* a = (nghttp2_ext_altsvc*)f->ext.payload;
            JS_SetPropertyStr(ctx, o, "origin", latin1_str(ctx, a->origin, a->origin_len));
            JS_SetPropertyStr(ctx, o, "value", latin1_str(ctx, a->field_value, a->field_value_len));
            break;
        }
        case NGHTTP2_ORIGIN: {
            auto* a = (nghttp2_ext_origin*)f->ext.payload;
            JSValue ov = JS_NewArray(ctx);
            for (size_t i = 0; i < a->nov; i++)
                JS_SetPropertyUint32(ctx, ov, (uint32_t)i, latin1_str(ctx, a->ov[i].origin, a->ov[i].origin_len));
            JS_SetPropertyStr(ctx, o, "origins", ov);
            break;
        }
        default:
            break;
    }
    JSValue a[] = {o};
    return call(h, "frame", 1, a);
}

int on_invalid_frame(nghttp2_session*, const nghttp2_frame* f, int lib_error, void* ud) {
    H2* h = (H2*)ud;
    JSValue a[] = {JS_NewInt32(h->ctx, frame_id(f)), JS_NewInt32(h->ctx, f->hd.type), JS_NewInt32(h->ctx, lib_error),
                   JS_NewBool(h->ctx, nghttp2_is_fatal(lib_error))};
    return call(h, "invalidFrame", 4, a);
}

int on_frame_not_sent(nghttp2_session*, const nghttp2_frame* f, int err, void* ud) {
    H2* h = (H2*)ud;
    JSValue a[] = {JS_NewInt32(h->ctx, f->hd.stream_id), JS_NewInt32(h->ctx, f->hd.type), JS_NewInt32(h->ctx, err),
                   JS_NewInt32(h->ctx, frame_id(f))};
    return call(h, "frameNotSent", 4, a);
}

int on_frame_sent(nghttp2_session*, const nghttp2_frame* f, void* ud) {
    H2* h = (H2*)ud;
    JSValue a[] = {JS_NewInt32(h->ctx, f->hd.type), JS_NewInt32(h->ctx, f->hd.stream_id),
                   JS_NewInt32(h->ctx, f->hd.flags)};
    return call(h, "frameSent", 3, a);
}

int on_stream_close(nghttp2_session*, int32_t id, uint32_t code, void* ud) {
    H2* h = (H2*)ud;
    JSValue a[] = {JS_NewInt32(h->ctx, id), JS_NewUint32(h->ctx, code)};
    return call(h, "streamClose", 2, a);
}

int on_invalid_header(nghttp2_session*, const nghttp2_frame*, nghttp2_rcbuf*, nghttp2_rcbuf*, uint8_t, void*) {
    return 0;  // as Node: ignored
}

int on_data_chunk(nghttp2_session*, uint8_t flags, int32_t id, const uint8_t* data, size_t len, void* ud) {
    H2* h = (H2*)ud;
    if (len == 0) return 0;
    JSValue a[] = {JS_NewInt32(h->ctx, id), JS_NewInt32(h->ctx, flags), u8(h->ctx, data, len)};
    return call(h, "data", 3, a);
}

nghttp2_ssize on_select_padding(nghttp2_session*, const nghttp2_frame* f, size_t max_payload, void* ud) {
    H2* h = (H2*)ud;
    size_t len = f->hd.length;
    if (h->padding == 2) return (nghttp2_ssize)max_payload;
    if (h->padding == 1) {
        size_t r = (len + 9) % 8;
        if (r == 0) return (nghttp2_ssize)len;
        size_t pad = len + (8 - r);
        return (nghttp2_ssize)(pad < max_payload ? pad : max_payload);
    }
    return (nghttp2_ssize)len;
}

int on_error(nghttp2_session*, int lib_error, const char* msg, size_t len, void* ud) {
    H2* h = (H2*)ud;
    JSValue a[] = {JS_NewInt32(h->ctx, lib_error), JS_NewStringLen(h->ctx, msg, len)};
    call(h, "error", 2, a);
    return 0;
}

// A DATA frame's payload: read(id, room) answers [bytes, flags] (flags: 1
// EOF, 2 no END_STREAM), or a negative nghttp2 error (DEFERRED: no data yet).
nghttp2_ssize on_read(nghttp2_session*, int32_t id, uint8_t* buf, size_t length, uint32_t* data_flags,
                      nghttp2_data_source*, void* ud) {
    H2* h = (H2*)ud;
    JSContext* ctx = h->ctx;
    JSValue r = JS_UNDEFINED;
    JSValue a[] = {JS_NewInt32(ctx, id), JS_NewFloat64(ctx, (double)length)};
    int rc = call(h, "read", 2, a, NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE, &r);
    if (JS_IsUndefined(r)) return rc ? rc : NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
    if (JS_IsNumber(r)) {
        JS_FreeValue(ctx, r);
        return rc;
    }
    JSValue bytes = JS_GetPropertyUint32(ctx, r, 0);
    JSValue fl = JS_GetPropertyUint32(ctx, r, 1);
    JS_FreeValue(ctx, r);
    int32_t flags = 0;
    JS_ToInt32(ctx, &flags, fl);
    JS_FreeValue(ctx, fl);
    std::string data;
    if (!JS_IsUndefined(bytes) && !JS_IsNull(bytes)) bytes_of(ctx, bytes, data);
    JS_FreeValue(ctx, bytes);
    size_t n = data.size() < length ? data.size() : length;
    if (n) std::memcpy(buf, data.data(), n);
    if (flags & 1) *data_flags |= NGHTTP2_DATA_FLAG_EOF;
    if (flags & 2) *data_flags |= NGHTTP2_DATA_FLAG_NO_END_STREAM;
    return (nghttp2_ssize)n;
}

nghttp2_session_callbacks* callbacks(bool padding) {
    static nghttp2_session_callbacks* cbs[2] = {nullptr, nullptr};
    static std::once_flag once;
    std::call_once(once, [] {
        for (int i = 0; i < 2; i++) {
            nghttp2_session_callbacks* c = nullptr;
            nghttp2_session_callbacks_new(&c);
            nghttp2_session_callbacks_set_on_begin_headers_callback(c, on_begin_headers);
            nghttp2_session_callbacks_set_on_header_callback2(c, on_header);
            nghttp2_session_callbacks_set_on_frame_recv_callback(c, on_frame_recv);
            nghttp2_session_callbacks_set_on_stream_close_callback(c, on_stream_close);
            nghttp2_session_callbacks_set_on_data_chunk_recv_callback(c, on_data_chunk);
            nghttp2_session_callbacks_set_on_frame_not_send_callback(c, on_frame_not_sent);
            nghttp2_session_callbacks_set_on_invalid_header_callback2(c, on_invalid_header);
            nghttp2_session_callbacks_set_error_callback2(c, on_error);
            nghttp2_session_callbacks_set_on_invalid_frame_recv_callback(c, on_invalid_frame);
            nghttp2_session_callbacks_set_on_frame_send_callback(c, on_frame_sent);
            if (i) nghttp2_session_callbacks_set_select_padding_callback2(c, on_select_padding);
            cbs[i] = c;
        }
    });
    return cbs[padding ? 1 : 0];
}

// ── the session object ──

void h2_finalizer(JSRuntime* rt, JSValue v) {
    H2* h = (H2*)JS_GetOpaque(v, g_h2_class_id);
    if (!h) return;
    if (h->s) nghttp2_session_del(h->s);
    JS_FreeValueRT(rt, h->cb);
    JS_FreeValueRT(rt, h->exc);
    delete h;
}

void h2_mark(JSRuntime* rt, JSValueConst v, JS_MarkFunc* mark) {
    H2* h = (H2*)JS_GetOpaque(v, g_h2_class_id);
    if (!h) return;
    JS_MarkValue(rt, h->cb, mark);
    JS_MarkValue(rt, h->exc, mark);
}

bool h2_class_ready(JSContext* ctx) {
    std::call_once(g_h2_class_once, [] { JS_NewClassID(&g_h2_class_id); });
    JSRuntime* rt = JS_GetRuntime(ctx);
    if (JS_IsRegisteredClass(rt, g_h2_class_id)) return true;
    JSClassDef def = {"Nghttp2Session", h2_finalizer, h2_mark, nullptr, nullptr};
    return JS_NewClass(rt, g_h2_class_id, &def) == 0;
}

int32_t i32(JSContext* ctx, int argc, JSValueConst* argv, int i, int32_t def = 0) {
    if (i >= argc || JS_IsUndefined(argv[i]) || JS_IsNull(argv[i])) return def;
    int32_t v = def;
    if (JS_ToInt32(ctx, &v, argv[i]) < 0) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return def;
    }
    return v;
}

uint32_t u32(JSContext* ctx, int argc, JSValueConst* argv, int i, uint32_t def = 0) {
    if (i >= argc || JS_IsUndefined(argv[i]) || JS_IsNull(argv[i])) return def;
    uint32_t v = def;
    if (JS_ToUint32(ctx, &v, argv[i]) < 0) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return def;
    }
    return v;
}

bool truthy(JSContext* ctx, int argc, JSValueConst* argv, int i) { return i < argc && JS_ToBool(ctx, argv[i]) > 0; }

double opt(JSContext* ctx, JSValueConst arr, uint32_t i) {
    JSValue v = JS_GetPropertyUint32(ctx, arr, i);
    double d = -1;
    if (JS_IsNumber(v)) JS_ToFloat64(ctx, &d, v);
    JS_FreeValue(ctx, v);
    return d;
}

#define H2FN(name) JSValue name(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
#define H2GET()                         \
    H2* h = get_h2(ctx, this_val);      \
    if (!h) return JS_EXCEPTION;        \
    (void)argc;                         \
    (void)argv

// nx.h2Session(type, options, callbacks): type 0 server, 1 client.
JSValue n_h2_session(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    if (!h2_class_ready(ctx)) return JS_ThrowOutOfMemory(ctx);
    int type = i32(ctx, argc, argv, 0);
    JSValueConst o = argc > 1 ? argv[1] : JS_UNDEFINED;
    nghttp2_option* op = nullptr;
    if (nghttp2_option_new(&op) != 0) return JS_ThrowOutOfMemory(ctx);
    nghttp2_option_set_no_closed_streams(op, 1);
    nghttp2_option_set_no_auto_window_update(op, 1);
    if (type == 1) {
        nghttp2_option_set_builtin_recv_extension_type(op, NGHTTP2_ALTSVC);
        nghttp2_option_set_builtin_recv_extension_type(op, NGHTTP2_ORIGIN);
    }
    double v;
    nghttp2_option_set_peer_max_concurrent_streams(op, (v = opt(ctx, o, 0)) >= 0 ? (uint32_t)v : 100);
    int padding = (v = opt(ctx, o, 1)) >= 0 ? (int)v : 0;
    if ((v = opt(ctx, o, 2)) >= 0) nghttp2_option_set_max_deflate_dynamic_table_size(op, (size_t)v);
    if ((v = opt(ctx, o, 3)) >= 0) nghttp2_option_set_max_reserved_remote_streams(op, (uint32_t)v);
    if ((v = opt(ctx, o, 4)) >= 0) nghttp2_option_set_max_send_header_block_length(op, (size_t)v);
    if ((v = opt(ctx, o, 5)) >= 0) nghttp2_option_set_max_settings(op, (size_t)v);
    if ((v = opt(ctx, o, 6)) >= 0) nghttp2_option_set_no_rfc9113_leading_and_trailing_ws_validation(op, (int)v);
    double burst = opt(ctx, o, 7), rate = opt(ctx, o, 8);
    if (burst >= 0 && rate >= 0) nghttp2_option_set_stream_reset_rate_limit(op, (uint64_t)burst, (uint64_t)rate);

    H2* h = new H2();
    h->ctx = ctx;
    h->padding = padding;
    nghttp2_mem mem = {h, h2_malloc, h2_free, h2_calloc, h2_realloc};
    nghttp2_session* s = nullptr;
    int rc = type == 1 ? nghttp2_session_client_new3(&s, callbacks(padding != 0), h, op, &mem)
                       : nghttp2_session_server_new3(&s, callbacks(padding != 0), h, op, &mem);
    nghttp2_option_del(op);
    if (rc != 0) {
        delete h;
        return JS_ThrowOutOfMemory(ctx);
    }
    h->s = s;
    h->cb = argc > 2 ? JS_DupValue(ctx, argv[2]) : JS_NewObject(ctx);
    JSValue obj = JS_NewObjectClass(ctx, (int)g_h2_class_id);
    if (JS_IsException(obj)) {
        nghttp2_session_del(s);
        JS_FreeValue(ctx, h->cb);
        delete h;
        return obj;
    }
    JS_SetOpaque(obj, h);
    return obj;
}

// recv(bytes): what nghttp2_session_mem_recv2 answers (bytes read, or < 0).
H2FN(h2_recv) {
    H2GET();
    std::string data;
    if (argc < 1 || !bytes_of(ctx, argv[0], data)) return JS_ThrowTypeError(ctx, "recv: bytes expected");
    nghttp2_ssize n = nghttp2_session_mem_recv2(h->s, (const uint8_t*)data.data(), data.size());
    return rethrow(h, JS_NewFloat64(ctx, (double)n));
}

// send(): every byte nghttp2 has to send now, as one Uint8Array, or null.
H2FN(h2_send) {
    H2GET();
    std::string out;
    const uint8_t* p = nullptr;
    nghttp2_ssize n;
    while ((n = nghttp2_session_mem_send2(h->s, &p)) > 0) out.append((const char*)p, (size_t)n);
    JSValue r = n < 0 && out.empty() ? JS_NewInt32(ctx, (int32_t)n)
                : out.empty()        ? JS_NULL
                                     : u8(ctx, (const uint8_t*)out.data(), out.size());
    return rethrow(h, r);
}

nghttp2_data_provider2 provider() {
    nghttp2_data_provider2 p;
    p.source.ptr = nullptr;
    p.read_callback = on_read;
    return p;
}

nghttp2_priority_spec pri(JSContext* ctx, int argc, JSValueConst* argv, int at) {
    nghttp2_priority_spec spec;
    if (at + 1 >= argc || JS_IsUndefined(argv[at]) || JS_IsUndefined(argv[at + 1])) {
        nghttp2_priority_spec_init(&spec, 0, 0, 0);
    } else {
        nghttp2_priority_spec_init(&spec, i32(ctx, argc, argv, at), i32(ctx, argc, argv, at + 1),
                                   truthy(ctx, argc, argv, at + 2) ? 1 : 0);
    }
    return spec;
}

// request(headers, count, withData, parent, weight, exclusive): the stream id, or < 0.
H2FN(h2_request) {
    H2GET();
    Nva nva;
    if (argc < 2 || !nva.parse(ctx, argv[0], argv[1])) return JS_EXCEPTION;
    nghttp2_priority_spec spec = pri(ctx, argc, argv, 3);
    nghttp2_data_provider2 prov = provider();
    int32_t r = nghttp2_submit_request2(h->s, &spec, nva.nv.data(), nva.nv.size(),
                                        truthy(ctx, argc, argv, 2) ? &prov : nullptr, nullptr);
    return JS_NewInt32(ctx, r);
}

// respond(id, headers, count, withData)
H2FN(h2_respond) {
    H2GET();
    Nva nva;
    if (argc < 3 || !nva.parse(ctx, argv[1], argv[2])) return JS_EXCEPTION;
    nghttp2_data_provider2 prov = provider();
    int r = nghttp2_submit_response2(h->s, i32(ctx, argc, argv, 0), nva.nv.data(), nva.nv.size(),
                                     truthy(ctx, argc, argv, 3) ? &prov : nullptr);
    return JS_NewInt32(ctx, r);
}

// info(id, headers, count): a HEADERS frame on its own (1xx, or trailers' kin).
H2FN(h2_info) {
    H2GET();
    Nva nva;
    if (argc < 3 || !nva.parse(ctx, argv[1], argv[2])) return JS_EXCEPTION;
    int r = nghttp2_submit_headers(h->s, NGHTTP2_FLAG_NONE, i32(ctx, argc, argv, 0), nullptr, nva.nv.data(),
                                   nva.nv.size(), nullptr);
    return JS_NewInt32(ctx, r);
}

// trailers(id, headers, count): no headers means an empty DATA frame that ends the stream.
H2FN(h2_trailers) {
    H2GET();
    Nva nva;
    if (argc < 3 || !nva.parse(ctx, argv[1], argv[2])) return JS_EXCEPTION;
    int32_t id = i32(ctx, argc, argv, 0);
    int r;
    if (nva.nv.empty()) {
        nghttp2_data_provider2 prov = provider();
        r = nghttp2_submit_data2(h->s, NGHTTP2_FLAG_END_STREAM, id, &prov);
    } else {
        r = nghttp2_submit_trailer(h->s, id, nva.nv.data(), nva.nv.size());
    }
    return JS_NewInt32(ctx, r);
}

// pushPromise(id, headers, count): the promised stream's id, or < 0.
H2FN(h2_push_promise) {
    H2GET();
    Nva nva;
    if (argc < 3 || !nva.parse(ctx, argv[1], argv[2])) return JS_EXCEPTION;
    int32_t r = nghttp2_submit_push_promise(h->s, NGHTTP2_FLAG_NONE, i32(ctx, argc, argv, 0), nva.nv.data(),
                                            nva.nv.size(), nullptr);
    return JS_NewInt32(ctx, r);
}

// priority(id, parent, weight, exclusive, silent)
H2FN(h2_priority) {
    H2GET();
    nghttp2_priority_spec spec = pri(ctx, argc, argv, 1);
    int32_t id = i32(ctx, argc, argv, 0);
    int r = truthy(ctx, argc, argv, 4) ? nghttp2_session_change_stream_priority(h->s, id, &spec)
                                       : nghttp2_submit_priority(h->s, NGHTTP2_FLAG_NONE, id, &spec);
    return JS_NewInt32(ctx, r);
}

H2FN(h2_rst_stream) {
    H2GET();
    return JS_NewInt32(ctx, nghttp2_submit_rst_stream(h->s, NGHTTP2_FLAG_NONE, i32(ctx, argc, argv, 0),
                                                      u32(ctx, argc, argv, 1)));
}

// ping(payload8 | null, ack)
H2FN(h2_ping) {
    H2GET();
    std::string p;
    uint8_t data[8] = {0};
    if (argc > 0 && bytes_of(ctx, argv[0], p)) std::memcpy(data, p.data(), p.size() < 8 ? p.size() : 8);
    return JS_NewInt32(ctx, nghttp2_submit_ping(h->s, truthy(ctx, argc, argv, 1) ? NGHTTP2_FLAG_ACK : 0, data));
}

// goaway(code, lastStreamId, opaque | undefined): lastStreamId <= 0 means the last one processed.
H2FN(h2_goaway) {
    H2GET();
    int32_t last = i32(ctx, argc, argv, 1);
    if (last <= 0) last = nghttp2_session_get_last_proc_stream_id(h->s);
    std::string data;
    if (argc > 2) bytes_of(ctx, argv[2], data);
    return JS_NewInt32(ctx, nghttp2_submit_goaway(h->s, NGHTTP2_FLAG_NONE, last, u32(ctx, argc, argv, 0),
                                                  (const uint8_t*)data.data(), data.size()));
}

std::vector<nghttp2_settings_entry> entries_of(JSContext* ctx, JSValueConst arr) {
    std::vector<nghttp2_settings_entry> iv;
    JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
    uint32_t n = 0;
    JS_ToUint32(ctx, &n, lv);
    JS_FreeValue(ctx, lv);
    for (uint32_t i = 0; i + 1 < n; i += 2) {
        JSValue k = JS_GetPropertyUint32(ctx, arr, i), v = JS_GetPropertyUint32(ctx, arr, i + 1);
        uint32_t kk = 0, vv = 0;
        JS_ToUint32(ctx, &kk, k);
        JS_ToUint32(ctx, &vv, v);
        JS_FreeValue(ctx, k);
        JS_FreeValue(ctx, v);
        iv.push_back(nghttp2_settings_entry{(int32_t)kk, vv});
    }
    return iv;
}

// settings([id, value, ...])
H2FN(h2_settings) {
    H2GET();
    auto iv = entries_of(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    return JS_NewInt32(ctx, nghttp2_submit_settings(h->s, NGHTTP2_FLAG_NONE, iv.data(), iv.size()));
}

// altsvc(id, origin, value)
H2FN(h2_altsvc) {
    H2GET();
    std::string origin, value;
    if (argc < 3 || !latin1_bytes(ctx, argv[1], origin) || !latin1_bytes(ctx, argv[2], value)) return JS_EXCEPTION;
    return JS_NewInt32(ctx, nghttp2_submit_altsvc(h->s, NGHTTP2_FLAG_NONE, i32(ctx, argc, argv, 0),
                                                  (const uint8_t*)origin.data(), origin.size(),
                                                  (const uint8_t*)value.data(), value.size()));
}

// origin([origins])
H2FN(h2_origin) {
    H2GET();
    std::vector<std::string> list;
    JSValueConst arr = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
    uint32_t n = 0;
    JS_ToUint32(ctx, &n, lv);
    JS_FreeValue(ctx, lv);
    for (uint32_t i = 0; i < n; i++) {
        JSValue s = JS_GetPropertyUint32(ctx, arr, i);
        std::string b;
        latin1_bytes(ctx, s, b);
        JS_FreeValue(ctx, s);
        list.push_back(std::move(b));
    }
    std::vector<nghttp2_origin_entry> ov;
    for (auto& s : list) ov.push_back(nghttp2_origin_entry{(uint8_t*)s.data(), s.size()});
    return JS_NewInt32(ctx, nghttp2_submit_origin(h->s, NGHTTP2_FLAG_NONE, ov.data(), ov.size()));
}

H2FN(h2_resume_data) {
    H2GET();
    return JS_NewInt32(ctx, nghttp2_session_resume_data(h->s, i32(ctx, argc, argv, 0)));
}

H2FN(h2_consume_stream) {
    H2GET();
    double n = 0;
    if (argc > 1) JS_ToFloat64(ctx, &n, argv[1]);
    return JS_NewInt32(ctx, nghttp2_session_consume_stream(h->s, i32(ctx, argc, argv, 0), (size_t)n));
}

H2FN(h2_consume_connection) {
    H2GET();
    double n = 0;
    if (argc > 0) JS_ToFloat64(ctx, &n, argv[0]);
    return JS_NewInt32(ctx, nghttp2_session_consume_connection(h->s, (size_t)n));
}

H2FN(h2_terminate) {
    H2GET();
    return JS_NewInt32(ctx, nghttp2_session_terminate_session(h->s, u32(ctx, argc, argv, 0)));
}

H2FN(h2_set_next_stream_id) {
    H2GET();
    return JS_NewInt32(ctx, nghttp2_session_set_next_stream_id(h->s, i32(ctx, argc, argv, 0)));
}

H2FN(h2_set_local_window_size) {
    H2GET();
    return JS_NewInt32(
        ctx, nghttp2_session_set_local_window_size(h->s, NGHTTP2_FLAG_NONE, 0, i32(ctx, argc, argv, 0)));
}

H2FN(h2_want_read) {
    H2GET();
    return JS_NewBool(ctx, nghttp2_session_want_read(h->s));
}

H2FN(h2_want_write) {
    H2GET();
    return JS_NewBool(ctx, nghttp2_session_want_write(h->s));
}

// The seven settings in Node's order (IDX_SETTINGS_*).
const nghttp2_settings_id kSettingsOrder[] = {
    NGHTTP2_SETTINGS_HEADER_TABLE_SIZE,   NGHTTP2_SETTINGS_ENABLE_PUSH,          NGHTTP2_SETTINGS_INITIAL_WINDOW_SIZE,
    NGHTTP2_SETTINGS_MAX_FRAME_SIZE,      NGHTTP2_SETTINGS_MAX_CONCURRENT_STREAMS, NGHTTP2_SETTINGS_MAX_HEADER_LIST_SIZE,
    NGHTTP2_SETTINGS_ENABLE_CONNECT_PROTOCOL};

JSValue settings_array(JSContext* ctx, nghttp2_session* s, uint32_t (*fn)(nghttp2_session*, nghttp2_settings_id)) {
    JSValue a = JS_NewArray(ctx);
    for (uint32_t i = 0; i < 7; i++) JS_SetPropertyUint32(ctx, a, i, JS_NewUint32(ctx, fn(s, kSettingsOrder[i])));
    return a;
}

H2FN(h2_local_settings) {
    H2GET();
    return settings_array(ctx, h->s, nghttp2_session_get_local_settings);
}

H2FN(h2_remote_settings) {
    H2GET();
    return settings_array(ctx, h->s, nghttp2_session_get_remote_settings);
}

// state(): Node's IDX_SESSION_STATE_* values.
H2FN(h2_state) {
    H2GET();
    nghttp2_session* s = h->s;
    double v[] = {(double)nghttp2_session_get_effective_local_window_size(s),
                  (double)nghttp2_session_get_effective_recv_data_length(s),
                  (double)nghttp2_session_get_next_stream_id(s),
                  (double)nghttp2_session_get_local_window_size(s),
                  (double)nghttp2_session_get_last_proc_stream_id(s),
                  (double)nghttp2_session_get_remote_window_size(s),
                  (double)nghttp2_session_get_outbound_queue_size(s),
                  (double)nghttp2_session_get_hd_deflate_dynamic_table_size(s),
                  (double)nghttp2_session_get_hd_inflate_dynamic_table_size(s)};
    JSValue a = JS_NewArray(ctx);
    for (uint32_t i = 0; i < 9; i++) JS_SetPropertyUint32(ctx, a, i, JS_NewFloat64(ctx, v[i]));
    return a;
}

// streamState(id): Node's IDX_STREAM_STATE_* values.
H2FN(h2_stream_state) {
    H2GET();
    int32_t id = i32(ctx, argc, argv, 0);
    nghttp2_stream* st = nghttp2_session_find_stream(h->s, id);
    double v[6] = {NGHTTP2_STREAM_STATE_IDLE, 0, 0, 0, 0, 0};
    if (st) {
        v[0] = nghttp2_stream_get_state(st);
        v[1] = nghttp2_stream_get_weight(st);
        v[2] = nghttp2_stream_get_sum_dependency_weight(st);
        v[3] = nghttp2_session_get_stream_local_close(h->s, id);
        v[4] = nghttp2_session_get_stream_remote_close(h->s, id);
        v[5] = nghttp2_session_get_stream_local_window_size(h->s, id);
    }
    JSValue a = JS_NewArray(ctx);
    for (uint32_t i = 0; i < 6; i++) JS_SetPropertyUint32(ctx, a, i, JS_NewFloat64(ctx, v[i]));
    return a;
}

H2FN(h2_memory) {
    H2GET();
    return JS_NewFloat64(ctx, (double)h->mem);
}

// destroy(): the nghttp2 session goes now; the object stays, unusable.
H2FN(h2_destroy) {
    H2* h = (H2*)JS_GetOpaque2(ctx, this_val, g_h2_class_id);
    (void)argc;
    (void)argv;
    if (!h) return JS_EXCEPTION;
    if (h->s) {
        nghttp2_session_del(h->s);
        h->s = nullptr;
    }
    JSValue cb = h->cb;
    h->cb = JS_UNDEFINED;
    JS_FreeValue(ctx, cb);
    return JS_UNDEFINED;
}

struct H2Method {
    const char* name;
    int len;
    JSCFunction* fn;
};
const H2Method kH2Proto[] = {
    {"recv", 1, h2_recv},
    {"send", 0, h2_send},
    {"request", 6, h2_request},
    {"respond", 4, h2_respond},
    {"info", 3, h2_info},
    {"trailers", 3, h2_trailers},
    {"pushPromise", 3, h2_push_promise},
    {"priority", 5, h2_priority},
    {"rstStream", 2, h2_rst_stream},
    {"ping", 2, h2_ping},
    {"goaway", 3, h2_goaway},
    {"settings", 1, h2_settings},
    {"altsvc", 3, h2_altsvc},
    {"origin", 1, h2_origin},
    {"resumeData", 1, h2_resume_data},
    {"consumeStream", 2, h2_consume_stream},
    {"consumeConnection", 1, h2_consume_connection},
    {"terminate", 1, h2_terminate},
    {"setNextStreamId", 1, h2_set_next_stream_id},
    {"setLocalWindowSize", 1, h2_set_local_window_size},
    {"wantRead", 0, h2_want_read},
    {"wantWrite", 0, h2_want_write},
    {"localSettings", 0, h2_local_settings},
    {"remoteSettings", 0, h2_remote_settings},
    {"state", 0, h2_state},
    {"streamState", 1, h2_stream_state},
    {"memory", 0, h2_memory},
    {"destroy", 0, h2_destroy},
};

// h2PackSettings([id, value, ...]): a SETTINGS payload, as an ArrayBuffer.
JSValue n_h2_pack_settings(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    auto iv = entries_of(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    std::vector<uint8_t> buf(iv.size() * 6 + 1);
    nghttp2_ssize n = nghttp2_pack_settings_payload2(buf.data(), buf.size(), iv.data(), iv.size());
    if (n < 0) return JS_UNDEFINED;
    return JS_NewArrayBufferCopy(ctx, buf.data(), (size_t)n);
}

JSValue n_h2_strerror(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    return JS_NewString(ctx, nghttp2_strerror(i32(ctx, argc, argv, 0)));
}

JSValue n_h2_is_fatal(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
    return JS_NewBool(ctx, nghttp2_is_fatal(i32(ctx, argc, argv, 0)));
}

}  // namespace

// Adds h2Session, h2PackSettings, h2Strerror and h2IsFatal to `nx`.
void register_http2(JSContext* ctx, JSValue nx) {
    if (!h2_class_ready(ctx)) return;
    JSValue proto = JS_NewObject(ctx);
    for (auto& m : kH2Proto) JS_SetPropertyStr(ctx, proto, m.name, JS_NewCFunction(ctx, m.fn, m.name, m.len));
    JS_SetClassProto(ctx, g_h2_class_id, proto);
    JS_SetPropertyStr(ctx, nx, "h2Session", JS_NewCFunction(ctx, n_h2_session, "h2Session", 3));
    JS_SetPropertyStr(ctx, nx, "h2PackSettings", JS_NewCFunction(ctx, n_h2_pack_settings, "h2PackSettings", 1));
    JS_SetPropertyStr(ctx, nx, "h2Strerror", JS_NewCFunction(ctx, n_h2_strerror, "h2Strerror", 1));
    JS_SetPropertyStr(ctx, nx, "h2IsFatal", JS_NewCFunction(ctx, n_h2_is_fatal, "h2IsFatal", 1));
}

}  // namespace oc::nxsh
