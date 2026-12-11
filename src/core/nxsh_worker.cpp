// nxsh_worker.cpp — node's threads: Workers, the ports between them, and
// the SharedArrayBuffers they share.
//
// A Worker is a node run of its own (c_js) on a thread of its own, with a
// copy of the shell, as a background job is. Every run has an inbox; a port
// is one end of a channel, owned by one inbox, or by none while a message
// carries it to another thread. A message is bytes (V8's serialization, made
// by romfs/js/node/internal_worker_messaging.js), the SharedArrayBuffers it
// shares and the ports it moves. The run's loop sleeps on its inbox (wait_ms
// in nxsh_js.cpp), so a message wakes it.
//
// nx.portPair()                       two ends of a new channel, owned here
// nx.portPost(id, kind, bytes, sabs, ports)
//                                     to the other end of id (every other port
//                                     of a BroadcastChannel); false when it is
//                                     closed. The ports given are on their way
// nx.portTake(id)                     [kind, bytes, sabs, ports]; null once the
//                                     other end closed and nothing is left (the
//                                     port is gone then); undefined: nothing yet
// nx.portUnshift(id, kind, bytes, sabs, ports)
//                                     back to the front of id's own queue
// nx.portReady()                      the ports here with something to take
// nx.portClose(id), nx.portSend(id), nx.portClaim(id)
//                                     close it; it leaves on a message; it
//                                     arrived here
// nx.channelJoin(name)                a BroadcastChannel's port
// nx.sabShare(sab)                    another SharedArrayBuffer on its memory,
//                                     or null when the memory is not shareable
// nx.workerStart(ctrl, port, cwd, stackMb)
//                                     a Worker on those two ends (sent first):
//                                     its threadId
// nx.workerStop(threadId)             terminate()
// nx.workerSelf()                     [threadId, ctrl, port] in a Worker, or null
//
// The control port carries what is not a message: the start (kind 6), the
// Worker's stdout and stderr (1, 2), its uncaught error (3), 'online' (5)
// and its exit code (4).

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "../platform/platform.hpp"
#include "../third_party/quickjs/quickjs.h"
#include "nxsh.hpp"

namespace oc::nxsh {

int c_js(Cmd& c);                                  // nxsh_js.cpp
void copy_shell_state(Shell& to, const Shell& from);   // nxsh.cpp

struct WorkerJob;

struct Inbox {
    std::condition_variable cv;
    bool signaled = false;
    Shell* sh = nullptr;
    Inbox* prev = nullptr;                  // the run this one is nested in
    std::vector<std::shared_ptr<WorkerJob>> kids;  // Workers started here
    int thread_id = 0, ctrl = 0, port = 0;  // a Worker's own
    WorkerJob* job = nullptr;               // the Worker this run is
    // The next threadId: one count for a node run and all its Workers.
    std::shared_ptr<std::atomic<int>> tids;
};

struct WorkerJob {
    Options opt;
    std::unique_ptr<Shell> sh;
    int thread_id = 0, ctrl = 0, port = 0;
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    Inbox* inbox = nullptr;   // the Worker's run's, while it runs (under g_mu)
    std::shared_ptr<std::atomic<int>> tids;
};

namespace {

// ── SharedArrayBuffer memory: counted, so it lives while any runtime holds it ──

std::mutex g_sab_mu;
std::unordered_map<void*, int> g_sabs;   // memory → references

void* sab_alloc(void*, size_t n) {
    void* p = std::calloc(1, n);
    if (!p) return nullptr;
    std::lock_guard<std::mutex> lk(g_sab_mu);
    g_sabs[p] = 1;
    return p;
}
// A shared WebAssembly.Memory's buffer is not ours: its memory is wasm3's.
void sab_unref(void*, void* p) {
    std::lock_guard<std::mutex> lk(g_sab_mu);
    auto it = g_sabs.find(p);
    if (it == g_sabs.end() || --it->second > 0) return;
    g_sabs.erase(it);
    std::free(p);
}
void sab_ref(void*, void* p) {
    std::lock_guard<std::mutex> lk(g_sab_mu);
    auto it = g_sabs.find(p);
    if (it != g_sabs.end()) it->second++;
}
bool sab_ours(void* p) {
    std::lock_guard<std::mutex> lk(g_sab_mu);
    return g_sabs.count(p) > 0;
}

// ── Ports ──

struct Sab {
    uint8_t* data;
    size_t len;
    int64_t max;
};

struct Msg {
    int kind = 0;
    std::string bytes;
    std::vector<Sab> sabs;
    std::vector<int> ports;
};


struct Port {
    int peer = 0;            // 0: none (it closed, or a BroadcastChannel)
    Inbox* owner = nullptr;  // null while it travels
    std::deque<Msg> q;
    bool closed = false;     // the other end closed: null once q is empty
    std::string channel;     // a BroadcastChannel's name
};

std::mutex g_mu;   // the ports, every inbox's fields and signals
std::map<int, Port> g_ports;
int g_next_port = 1;
thread_local Inbox* t_inbox = nullptr;

thread_local WorkerJob* t_starting = nullptr;   // the Worker the next c_js on this thread is

void signal(Inbox* in) {
    if (!in) return;
    in->signaled = true;
    in->cv.notify_all();
}

void close_locked(int id);

void drop_locked(Msg& m) {
    for (auto& s : m.sabs) sab_unref(nullptr, s.data);
    m.sabs.clear();
    for (int p : m.ports) close_locked(p);
    m.ports.clear();
}

void close_locked(int id) {
    auto it = g_ports.find(id);
    if (it == g_ports.end()) return;
    Port p = std::move(it->second);
    g_ports.erase(it);
    if (p.peer) {
        auto pe = g_ports.find(p.peer);
        if (pe != g_ports.end()) {
            pe->second.peer = 0;
            pe->second.closed = true;
            signal(pe->second.owner);
        }
    }
    for (auto& m : p.q) drop_locked(m);
}

void post_locked(Port& to, Msg&& m) {
    to.q.push_back(std::move(m));
    signal(to.owner);
}

int new_port_locked(Inbox* owner) {
    int id = g_next_port++;
    g_ports[id].owner = owner;
    return id;
}

// For the C++ side (a Worker's output and exit): to the other end of id.
void post_raw(int id, int kind, const std::string& bytes) {
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_ports.find(id);
    if (it == g_ports.end() || !it->second.peer) return;
    auto pe = g_ports.find(it->second.peer);
    if (pe == g_ports.end()) return;
    Msg m;
    m.kind = kind;
    m.bytes = bytes;
    post_locked(pe->second, std::move(m));
}

Port* owned_locked(int id) {
    auto it = g_ports.find(id);
    if (it == g_ports.end() || it->second.owner != t_inbox || !t_inbox) return nullptr;
    return &it->second;
}

int32_t arg_i32(JSContext* ctx, int argc, JSValueConst* argv, int i) {
    int32_t v = 0;
    if (i < argc) JS_ToInt32(ctx, &v, argv[i]);
    return v;
}

#define NATIVE(name) JSValue name(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv)

NATIVE(n_port_pair) {
    (void)argc;
    (void)argv;
    if (!t_inbox) return JS_ThrowTypeError(ctx, "no inbox");
    int a, b;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        a = new_port_locked(t_inbox);
        b = new_port_locked(t_inbox);
        g_ports[a].peer = b;
        g_ports[b].peer = a;
    }
    JSValue arr = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, arr, 0, JS_NewInt32(ctx, a));
    JS_SetPropertyUint32(ctx, arr, 1, JS_NewInt32(ctx, b));
    return arr;
}

// A message from (id, kind, bytes, sabs, ports) arguments.
bool read_msg(JSContext* ctx, int argc, JSValueConst* argv, Msg& m) {
    m.kind = arg_i32(ctx, argc, argv, 1);
    if (argc > 2) {
        size_t n = 0;
        uint8_t* p = JS_GetArrayBuffer(ctx, &n, argv[2]);
        if (!p) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            JSValue buf = JS_GetPropertyStr(ctx, argv[2], "buffer");
            uint32_t off = 0, len = 0;
            JSValue o = JS_GetPropertyStr(ctx, argv[2], "byteOffset");
            JSValue l = JS_GetPropertyStr(ctx, argv[2], "byteLength");
            JS_ToUint32(ctx, &off, o);
            JS_ToUint32(ctx, &len, l);
            JS_FreeValue(ctx, o);
            JS_FreeValue(ctx, l);
            p = JS_GetArrayBuffer(ctx, &n, buf);
            JS_FreeValue(ctx, buf);
            if (!p || (size_t)off + len > n) return false;
            m.bytes.assign((const char*)p + off, len);
        } else {
            m.bytes.assign((const char*)p, n);
        }
    }
    auto list = [&](int i, auto&& each) {
        if (argc <= i || !JS_IsArray(ctx, argv[i])) return;
        uint32_t n = 0;
        JSValue lv = JS_GetPropertyStr(ctx, argv[i], "length");
        JS_ToUint32(ctx, &n, lv);
        JS_FreeValue(ctx, lv);
        for (uint32_t k = 0; k < n; k++) {
            JSValue v = JS_GetPropertyUint32(ctx, argv[i], k);
            each(v);
            JS_FreeValue(ctx, v);
        }
    };
    list(3, [&](JSValue v) {
        size_t len = 0;
        int64_t max = -1;
        uint8_t* d = JS_GetSharedArrayBuffer(ctx, &len, &max, v);
        if (d && sab_ours(d)) {
            sab_ref(nullptr, d);
            m.sabs.push_back({d, len, max});
        } else {
            // a shared WebAssembly.Memory's: its bytes as they are now
            auto* c = (uint8_t*)sab_alloc(nullptr, len ? len : 1);
            if (c && d) std::memcpy(c, d, len);
            m.sabs.push_back({c, c ? len : 0, -1});
        }
    });
    list(4, [&](JSValue v) {
        int32_t p = 0;
        JS_ToInt32(ctx, &p, v);
        m.ports.push_back(p);
    });
    return true;
}

NATIVE(n_port_post) {
    int id = arg_i32(ctx, argc, argv, 0);
    Msg m;
    if (!read_msg(ctx, argc, argv, m)) {
        std::lock_guard<std::mutex> lk(g_mu);
        drop_locked(m);
        return JS_ThrowTypeError(ctx, "portPost: bad bytes");
    }
    std::lock_guard<std::mutex> lk(g_mu);
    Port* from = owned_locked(id);
    if (from && !from->channel.empty()) {
        std::string name = from->channel;
        for (auto& kv : g_ports) {
            // the channels of this thread have it from JavaScript
            if (kv.second.owner == t_inbox || kv.second.channel != name) continue;
            Msg copy;
            copy.kind = m.kind;
            copy.bytes = m.bytes;
            copy.sabs = m.sabs;
            for (auto& s : copy.sabs) sab_ref(nullptr, s.data);
            post_locked(kv.second, std::move(copy));
        }
        drop_locked(m);
        return JS_TRUE;
    }
    Port* to = nullptr;
    if (from && from->peer) {
        auto it = g_ports.find(from->peer);
        if (it != g_ports.end()) to = &it->second;
    }
    if (!to) {
        drop_locked(m);
        return JS_FALSE;
    }
    post_locked(*to, std::move(m));
    return JS_TRUE;
}

// Back to the front of a port's own queue: what JavaScript took and had not
// delivered when the port left for another thread.
NATIVE(n_port_unshift) {
    int id = arg_i32(ctx, argc, argv, 0);
    Msg m;
    bool ok = read_msg(ctx, argc, argv, m);
    std::lock_guard<std::mutex> lk(g_mu);
    Port* p = owned_locked(id);
    if (!ok || !p) {
        drop_locked(m);
        return JS_FALSE;
    }
    p->q.push_front(std::move(m));
    return JS_TRUE;
}

NATIVE(n_port_take) {
    int id = arg_i32(ctx, argc, argv, 0);
    Msg m;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        Port* p = owned_locked(id);
        if (!p) return JS_NULL;
        if (p->q.empty()) {
            if (!p->closed) return JS_UNDEFINED;
            g_ports.erase(id);
            return JS_NULL;
        }
        m = std::move(p->q.front());
        p->q.pop_front();
    }
    JSValue out = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, out, 0, JS_NewInt32(ctx, m.kind));
    JS_SetPropertyUint32(ctx, out, 1, JS_NewArrayBufferCopy(ctx, (const uint8_t*)m.bytes.data(), m.bytes.size()));
    JSValue sabs = JS_NewArray(ctx);
    for (size_t i = 0; i < m.sabs.size(); i++) {
        JSValue s = JS_NewSharedArrayBufferFrom(ctx, m.sabs[i].data, m.sabs[i].len, m.sabs[i].max);
        if (JS_IsException(s)) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            s = JS_NULL;
        }
        JS_SetPropertyUint32(ctx, sabs, (uint32_t)i, s);
        sab_unref(nullptr, m.sabs[i].data);   // the message's reference: the new buffer has its own
    }
    JS_SetPropertyUint32(ctx, out, 2, sabs);
    JSValue ports = JS_NewArray(ctx);
    for (size_t i = 0; i < m.ports.size(); i++) JS_SetPropertyUint32(ctx, ports, (uint32_t)i, JS_NewInt32(ctx, m.ports[i]));
    JS_SetPropertyUint32(ctx, out, 3, ports);
    return out;
}

NATIVE(n_port_ready) {
    (void)argc;
    (void)argv;
    JSValue arr = JS_NewArray(ctx);
    if (!t_inbox) return arr;
    std::vector<int> ids;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        t_inbox->signaled = false;
        for (auto& kv : g_ports)
            if (kv.second.owner == t_inbox && (!kv.second.q.empty() || kv.second.closed)) ids.push_back(kv.first);
    }
    for (size_t i = 0; i < ids.size(); i++) JS_SetPropertyUint32(ctx, arr, (uint32_t)i, JS_NewInt32(ctx, ids[i]));
    return arr;
}

NATIVE(n_port_close) {
    int id = arg_i32(ctx, argc, argv, 0);
    std::lock_guard<std::mutex> lk(g_mu);
    if (owned_locked(id)) close_locked(id);
    return JS_UNDEFINED;
}

NATIVE(n_port_send) {
    int id = arg_i32(ctx, argc, argv, 0);
    std::lock_guard<std::mutex> lk(g_mu);
    Port* p = owned_locked(id);
    if (!p) return JS_FALSE;
    p->owner = nullptr;
    return JS_TRUE;
}

NATIVE(n_port_claim) {
    int id = arg_i32(ctx, argc, argv, 0);
    std::lock_guard<std::mutex> lk(g_mu);
    auto it = g_ports.find(id);
    if (it == g_ports.end() || it->second.owner || !t_inbox) return JS_FALSE;
    it->second.owner = t_inbox;
    if (!it->second.q.empty() || it->second.closed) signal(t_inbox);
    return JS_TRUE;
}

NATIVE(n_channel_join) {
    if (!t_inbox) return JS_ThrowTypeError(ctx, "no inbox");
    const char* s = argc > 0 ? JS_ToCString(ctx, argv[0]) : nullptr;
    std::string name = s ? s : "";
    if (s) JS_FreeCString(ctx, s);
    std::lock_guard<std::mutex> lk(g_mu);
    int id = new_port_locked(t_inbox);
    g_ports[id].channel = "#" + name;   // never empty
    return JS_NewInt32(ctx, id);
}

NATIVE(n_sab_share) {
    size_t len = 0;
    int64_t max = -1;
    uint8_t* d = argc > 0 ? JS_GetSharedArrayBuffer(ctx, &len, &max, argv[0]) : nullptr;
    if (!d || !sab_ours(d)) return JS_NULL;
    return JS_NewSharedArrayBufferFrom(ctx, d, len, max);
}

void run_worker(const std::shared_ptr<WorkerJob>& job) {
    char base = 0;
    job->sh->set_stack_base(&base);
    static const std::string kNoInput;
    Cmd c{job->sh.get(), {"node"}, &kNoInput, false};
    t_starting = job.get();
    int st = 1;
    try {
        st = c_js(c);
    } catch (const Denied& d) {
        c.err += "node: " + d.message + "\n";
        st = 1;
    } catch (...) {
        st = 1;
    }
    t_starting = nullptr;
    if (job->sh->killed.load()) {
        st = 1;   // terminate(): what it was saying stops there
    } else {
        if (!c.out.empty()) post_raw(job->ctrl, 1, c.out);
        if (!c.err.empty()) post_raw(job->ctrl, 2, c.err);
    }
    post_raw(job->ctrl, 4, std::to_string(st));
    {
        std::lock_guard<std::mutex> lk(g_mu);
        close_locked(job->ctrl);
    }
    std::lock_guard<std::mutex> lk(job->m);
    job->done = true;
    job->cv.notify_all();
}

NATIVE(n_worker_start) {
    Inbox* in = t_inbox;
    if (!in || !in->sh) return JS_ThrowTypeError(ctx, "no inbox");
    Shell& sh = *in->sh;
    auto job = std::make_shared<WorkerJob>();
    job->ctrl = arg_i32(ctx, argc, argv, 0);
    job->port = arg_i32(ctx, argc, argv, 1);
    std::string cwd = sh.cwd;
    if (argc > 2 && JS_IsString(argv[2])) {
        const char* s = JS_ToCString(ctx, argv[2]);
        if (s) {
            cwd = s;
            JS_FreeCString(ctx, s);
        }
    }
    double mb = 4;
    if (argc > 3) JS_ToFloat64(ctx, &mb, argv[3]);
    if (!(mb >= 1)) mb = 1;
    if (mb > 8) mb = 8;
    size_t stack = (size_t)(mb * 1024 * 1024);
    job->opt = sh.opt;
    job->opt.on_output = nullptr;
    job->opt.timeout_ms = 0;
    job->opt.stack_size = stack;
    auto bw = sh.opt.before_write;
    auto mu = sh.write_mu;
    if (bw) job->opt.before_write = [bw, mu](const std::string& p) {
        std::lock_guard<std::mutex> lk(*mu);
        bw(p);
    };
    job->sh = std::make_unique<Shell>(job->opt);
    Shell& w = *job->sh;
    copy_shell_state(w, sh);
    w.err_sink = nullptr;
    w.deadline_ms = sh.deadline_ms;
    w.parent_term = &sh;
    w.write_mu = std::make_shared<std::mutex>();
    w.cwd = cwd;
    job->tids = in->tids;
    job->thread_id = (*in->tids)++;
    {
        // Workers that ended go, with their copies of the shell.
        std::lock_guard<std::mutex> lk(g_mu);
        auto& ks = in->kids;
        for (size_t i = ks.size(); i-- > 0;) {
            bool done;
            {
                std::lock_guard<std::mutex> jl(ks[i]->m);
                done = ks[i]->done;
            }
            if (done) ks.erase(ks.begin() + (long)i);
        }
        ks.push_back(job);
    }
    platform::spawn_thread([job] { run_worker(job); }, stack);
    return JS_NewInt32(ctx, job->thread_id);
}

NATIVE(n_worker_stop) {
    int tid = arg_i32(ctx, argc, argv, 0);
    if (!t_inbox) return JS_UNDEFINED;
    std::lock_guard<std::mutex> lk(g_mu);
    for (auto& k : t_inbox->kids) {
        if (k->thread_id != tid) continue;
        k->sh->killed = true;
        signal(k->inbox);
    }
    return JS_UNDEFINED;
}

NATIVE(n_worker_self) {
    (void)argc;
    (void)argv;
    if (!t_inbox || !t_inbox->thread_id) return JS_NULL;
    JSValue arr = JS_NewArray(ctx);
    JS_SetPropertyUint32(ctx, arr, 0, JS_NewInt32(ctx, t_inbox->thread_id));
    JS_SetPropertyUint32(ctx, arr, 1, JS_NewInt32(ctx, t_inbox->ctrl));
    JS_SetPropertyUint32(ctx, arr, 2, JS_NewInt32(ctx, t_inbox->port));
    return arr;
}

struct Native {
    const char* name;
    JSCFunction* fn;
    int len;
};
const Native kWorkerFuncs[] = {
    {"portPair", n_port_pair, 0},     {"portPost", n_port_post, 5},       {"portTake", n_port_take, 1},
    {"portUnshift", n_port_unshift, 5},
    {"portReady", n_port_ready, 0},   {"portClose", n_port_close, 1},     {"portSend", n_port_send, 1},
    {"portClaim", n_port_claim, 1},   {"channelJoin", n_channel_join, 1}, {"sabShare", n_sab_share, 1},
    {"workerStart", n_worker_start, 4}, {"workerStop", n_worker_stop, 1}, {"workerSelf", n_worker_self, 0},
};

}  // namespace

// ── For nxsh_js.cpp ──

void register_worker(JSContext* ctx, JSValue nx) {
    for (auto& n : kWorkerFuncs) JS_SetPropertyStr(ctx, nx, n.name, JS_NewCFunction(ctx, n.fn, n.name, n.len));
}

// Every runtime: SharedArrayBuffers in counted memory, and Atomics.wait.
void worker_runtime(JSRuntime* rt) {
    JSSharedArrayBufferFunctions sf{};
    sf.sab_alloc = sab_alloc;
    sf.sab_free = sab_unref;
    sf.sab_dup = sab_ref;
    JS_SetSharedArrayBufferFunctions(rt, &sf);
    JS_SetCanBlock(rt, 1);
}

// A run's inbox, current on this thread until inbox_close. The first run on a
// Worker's thread is that Worker: its ends of the two ports are claimed.
Inbox* inbox_open(Shell* sh) {
    auto* in = new Inbox;
    in->sh = sh;
    in->tids = std::make_shared<std::atomic<int>>(1);
    in->prev = t_inbox;
    t_inbox = in;
    if (WorkerJob* job = t_starting) {
        t_starting = nullptr;
        std::lock_guard<std::mutex> lk(g_mu);
        in->thread_id = job->thread_id;
        in->ctrl = job->ctrl;
        in->port = job->port;
        for (int id : {job->ctrl, job->port}) {
            auto it = g_ports.find(id);
            if (it != g_ports.end()) it->second.owner = in;
        }
        job->inbox = in;
        in->job = job;
        in->tids = job->tids;
        if (job->sh->killed.load()) signal(in);
    }
    return in;
}

// The run is over: its Workers are stopped and waited for, and its ports
// close (a Worker's control port stays, for its exit code).
void inbox_close(Inbox* in) {
    std::vector<std::shared_ptr<WorkerJob>> kids;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        kids = in->kids;
        for (auto& k : kids) {
            k->sh->killed = true;
            signal(k->inbox);
        }
    }
    for (auto& k : kids) {
        std::unique_lock<std::mutex> lk(k->m);
        k->cv.wait(lk, [&] { return k->done; });
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        std::vector<int> mine;
        for (auto& kv : g_ports)
            if (kv.second.owner == in && kv.first != in->ctrl) mine.push_back(kv.first);
        for (int id : mine) close_locked(id);
        if (in->ctrl) {
            auto it = g_ports.find(in->ctrl);
            if (it != g_ports.end()) it->second.owner = nullptr;
        }
        if (in->job) in->job->inbox = nullptr;
        t_inbox = in->prev;
    }
    delete in;
}

// Sleeps up to ms, or until a message comes: whether one came.
bool inbox_wait(Inbox* in, int ms) {
    std::unique_lock<std::mutex> lk(g_mu);
    if (in->signaled) return true;
    in->cv.wait_for(lk, std::chrono::milliseconds(ms), [&] { return in->signaled; });
    return in->signaled;
}

bool inbox_signaled(Inbox* in) {
    std::lock_guard<std::mutex> lk(g_mu);
    return in->signaled;
}

// A Worker's stdout (1) and stderr (2) go to its parent, which prints them.
bool inbox_output(Inbox* in, int fd, const std::string& data) {
    if (!in || !in->thread_id) return false;
    if (!data.empty()) post_raw(in->ctrl, fd, data);
    return true;
}

}  // namespace oc::nxsh
