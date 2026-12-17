// ecma_regex.cpp — see ecma_regex.hpp.
#include "ecma_regex.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

extern "C" {
#include "../third_party/quickjs/libregexp.h"
#include "../third_party/quickjs/quickjs.h"
}

namespace oc {

EcmaRegex::~EcmaRegex() { release(); }

EcmaRegex::EcmaRegex(EcmaRegex&& o) noexcept { *this = std::move(o); }

EcmaRegex& EcmaRegex::operator=(EcmaRegex&& o) noexcept {
    if (this == &o) return *this;
    release();
    bc_ = std::move(o.bc_);
    full_bc_ = std::move(o.full_bc_);
    pattern_ = std::move(o.pattern_);
    flags_ = o.flags_;
    rt_ = o.rt_;
    ctx_ = o.ctx_;
    o.rt_ = o.ctx_ = nullptr;
    o.bc_.clear();
    o.full_bc_.clear();
    return *this;
}

#ifdef OCNX_AGENTD
// The headless agent has QuickJS's regular expressions without the rest of
// QuickJS: libregexp asks its host for memory and for a stack check.
static char g_no_runtime;
extern "C" {
void* lre_realloc(void*, void* ptr, size_t size) {
    if (!size) {
        free(ptr);
        return nullptr;
    }
    return realloc(ptr, size);
}
// opaque: a byte on the stack where the compile or match started.
int lre_check_stack_overflow(void* opaque, size_t alloca_size) {
    char here;
    const char* top = (const char*)opaque;
    size_t used = top > &here ? (size_t)(top - &here) : (size_t)(&here - top);
    return used + alloca_size > 48 * 1024;
}
int lre_check_timeout(void*) { return 0; }
}

void EcmaRegex::release() { ctx_ = rt_ = nullptr; }

bool EcmaRegex::ensure_runtime() {
    ctx_ = rt_ = &g_no_runtime;
    return true;
}
#else
void EcmaRegex::release() {
    if (ctx_) JS_FreeContext((JSContext*)ctx_);
    if (rt_) JS_FreeRuntime((JSRuntime*)rt_);
    ctx_ = rt_ = nullptr;
}

bool EcmaRegex::ensure_runtime() {
    if (ctx_) return true;
    JSRuntime* rt = JS_NewRuntime();
    if (!rt) return false;
    // Only the pattern's parser recurses; keep it well inside a thread's stack.
    JS_SetMaxStackSize(rt, 64 * 1024);
    JSContext* ctx = JS_NewContextRaw(rt);
    if (!ctx) {
        JS_FreeRuntime(rt);
        return false;
    }
    rt_ = rt;
    ctx_ = ctx;
    return true;
}
#endif

// Bytes from 0x80 up stand for themselves: each becomes the UTF-8 of the
// code point with its value, which libregexp reads back as that one byte.
static std::string bytes_as_latin1(const std::string& p) {
    std::string out;
    out.reserve(p.size());
    for (unsigned char c : p) {
        if (c < 0x80) {
            out += (char)c;
        } else {
            out += (char)(0xC0 | (c >> 6));
            out += (char)(0x80 | (c & 0x3F));
        }
    }
    return out;
}

static bool compile_one(void* ctx, const std::string& pattern, int flags, std::vector<uint8_t>& out, std::string& err) {
    int re_flags = 0;
    if (flags & EcmaRegex::kIcase) re_flags |= LRE_FLAG_IGNORECASE;
    if (flags & EcmaRegex::kMultiline) re_flags |= LRE_FLAG_MULTILINE;
    if (flags & EcmaRegex::kDotAll) re_flags |= LRE_FLAG_DOTALL;
    std::string p = bytes_as_latin1(pattern);
    char msg[128] = {0};
    int len = 0;
#ifdef OCNX_AGENTD
    char mark;
    ctx = &mark;
#endif
    uint8_t* bc = lre_compile(&len, msg, sizeof msg, p.c_str(), p.size(), re_flags, ctx);
    if (!bc) {
        err = msg[0] ? msg : "out of memory";
        return false;
    }
    out.assign(bc, bc + len);
    lre_realloc(ctx, bc, 0);
    return true;
}

bool EcmaRegex::compile(const std::string& pattern, int flags, std::string& err) {
    bc_.clear();
    full_bc_.clear();
    if (!ensure_runtime()) {
        err = "out of memory";
        return false;
    }
    pattern_ = pattern;
    flags_ = flags;
    return compile_one(ctx_, pattern, flags, bc_, err);
}

int EcmaRegex::groups() const { return bc_.empty() ? 0 : lre_get_capture_count(bc_.data()) - 1; }

bool EcmaRegex::run(const std::vector<uint8_t>& bc, const char* text, size_t len, size_t from, std::vector<long>* m) const {
    if (bc.empty() || from > len || len > 0x7fffffff) return false;
    int n = lre_get_alloc_count(bc.data());
    std::vector<uint8_t*> cap((size_t)std::max(n, 2));
#ifdef OCNX_AGENTD
    char mark;
    void* opaque = &mark;
#else
    void* opaque = ctx_;
#endif
    int r = lre_exec(cap.data(), bc.data(), (const uint8_t*)text, (int)from, (int)len, 0, opaque);
    if (r != 1) return false;
    if (m) {
        int groups = lre_get_capture_count(bc.data());
        m->assign((size_t)groups * 2, -1);
        for (int i = 0; i < groups * 2; i += 2) {
            if (!cap[i] || !cap[i + 1]) continue;
            (*m)[i] = (long)(cap[i] - (const uint8_t*)text);
            (*m)[i + 1] = (long)(cap[i + 1] - (const uint8_t*)text);
        }
    }
    return true;
}

bool EcmaRegex::search(const char* text, size_t len, size_t from, std::vector<long>* m) const {
    return run(bc_, text, len, from, m);
}

bool EcmaRegex::full_match(const char* text, size_t len) const {
    if (bc_.empty()) return false;
    if (full_bc_.empty()) {
        std::string err;
        // Without the multiline flag ^ and $ hold only at the ends.
        auto* self = const_cast<EcmaRegex*>(this);
        if (!compile_one(ctx_, "^(?:" + pattern_ + ")$", flags_ & ~kMultiline, self->full_bc_, err)) return false;
    }
    return run(full_bc_, text, len, 0, nullptr);
}

std::string ecma_quote(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (strchr("\\^$.|?*+()[]{}/-", c)) out += '\\';
        out += c;
    }
    return out;
}

}  // namespace oc
