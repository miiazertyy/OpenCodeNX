// nxsh_sshagent.cpp — ssh-agent and ssh-add, with OpenSSH's options and
// messages.
//
// The console runs no daemons and has no Unix-domain sockets, so an agent
// lives in the app: ssh-agent makes one, names it with the path it prints in
// SSH_AUTH_SOCK (an empty file stands there, in a directory of its own under
// $TMPDIR), and it holds its keys in memory until ssh-agent -k, kill PID or
// the app ends. ssh-add, ssh's logins and the agent forwarded with ssh -A
// all speak the agent protocol to it (draft-miller-ssh-agent): listing
// keys, signing with them (Ed25519, ECDSA, RSA with SHA-1, SHA-256 and
// SHA-512), adding keys with a lifetime, removing them, and locking.
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>

#include "nxsh_cmd.hpp"
#include "nxsh_ssh.hpp"
#include "platform/platform.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh::ssh {

// ─── The agent ───────────────────────────────────────────────────────────────

struct AgentKey {
    PrivateKey k;
    int64_t expires = 0;   // ms since 1970; 0: never
    bool confirm = false;  // ssh-add -c: each use asks, which the console can't
};

struct Agent {
    std::mutex m;
    std::string path;      // the socket, as SSH_AUTH_SOCK names it
    std::string dir;       // the directory made for it ("" for -a)
    int pid = 0;
    int64_t life = 0;      // ssh-agent -t: seconds a key stays (0: for good)
    std::vector<AgentKey> keys;
    bool locked = false;
    std::string lock_pass;
    bool stopped = false;
    std::condition_variable cv;
};

namespace {

enum : unsigned char {
    kFailure = 5,
    kSuccess = 6,
    kRequestIdentities = 11,
    kIdentitiesAnswer = 12,
    kSignRequest = 13,
    kSignResponse = 14,
    kAddIdentity = 17,
    kRemoveIdentity = 18,
    kRemoveAll = 19,
    kLock = 22,
    kUnlock = 23,
    kAddIdConstrained = 25,
    kConstrainLifetime = 1,
    kConstrainConfirm = 2,
};

std::mutex g_mu;
std::map<std::string, std::shared_ptr<Agent>> g_agents;   // by socket path

void put_u32(std::string& o, uint32_t v) {
    for (int sh = 24; sh >= 0; sh -= 8) o += (char)((v >> sh) & 0xff);
}
void put_str(std::string& o, const std::string& s) {
    put_u32(o, (uint32_t)s.size());
    o += s;
}

struct In {
    const std::string& d;
    size_t p;
    bool ok = true;
    In(const std::string& s, size_t pos) : d(s), p(pos) {}
    uint32_t u32() {
        if (p + 4 > d.size()) {
            ok = false;
            return 0;
        }
        uint32_t v = 0;
        for (int i = 0; i < 4; i++) v = v << 8 | (unsigned char)d[p + i];
        p += 4;
        return v;
    }
    int byte() {
        if (p >= d.size()) {
            ok = false;
            return 0;
        }
        return (unsigned char)d[p++];
    }
    std::string str() {
        uint32_t n = u32();
        if (!ok || p + n > d.size()) {
            ok = false;
            return "";
        }
        std::string s = d.substr(p, n);
        p += n;
        return s;
    }
};

std::string one(unsigned char type) { return std::string(1, (char)type); }

void drop_expired(Agent& a) {
    int64_t now = now_ms();
    a.keys.erase(std::remove_if(a.keys.begin(), a.keys.end(),
                                [&](const AgentKey& k) { return k.expires && k.expires <= now; }),
                 a.keys.end());
}

// OpenSSH's time spans: 90, 90s, 10m, 1h30m, 2d, 1w. -1 if not one.
long long convtime(const std::string& s) {
    if (s.empty()) return -1;
    long long total = 0;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = i;
        while (j < s.size() && isdigit((unsigned char)s[j])) j++;
        if (j == i) return -1;
        long long n = atoll(s.substr(i, j - i).c_str());
        long long mult = 1;
        if (j < s.size()) {
            switch (s[j]) {
            case 's': case 'S': mult = 1; break;
            case 'm': case 'M': mult = 60; break;
            case 'h': case 'H': mult = 3600; break;
            case 'd': case 'D': mult = 86400; break;
            case 'w': case 'W': mult = 604800; break;
            default: return -1;
            }
            j++;
        }
        total += n * mult;
        if (total > 0x7fffffffLL) return -1;
        i = j;
    }
    return total;
}

void stop_agent(const std::shared_ptr<Agent>& a) {
    {
        std::lock_guard<std::mutex> lk(a->m);
        if (a->stopped) return;
        a->stopped = true;
        a->keys.clear();
        a->lock_pass.clear();
    }
    a->cv.notify_all();
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_agents.find(a->path);
        if (it != g_agents.end() && it->second == a) g_agents.erase(it);
    }
    vfs::remove_file(a->path);
    // Its directory goes too, as ssh-agent's does, if nothing else is in it.
    std::vector<vfs::Entry> left;
    if (!a->dir.empty() && vfs::list_dir(a->dir, left) && left.empty()) vfs::remove_tree(a->dir);
}

}  // namespace

std::string agent_socket(Cmd& c, const std::string& setting) {
    std::string v = setting;
    if (v.empty() || v == "yes" || v == "SSH_AUTH_SOCK") v = c.sh->get("SSH_AUTH_SOCK");
    else if (v == "none" || v == "no") return "";
    else if (v[0] == '$') v = c.sh->get(v.substr(1));
    if (v.empty()) return "";
    if (v == "~" || v.compare(0, 2, "~/") == 0) v = home_dir(c) + v.substr(1);
    return vfs::normalize(c.sh->cwd, v);
}

std::shared_ptr<Agent> agent_at(Cmd& c, const std::string& sock, std::string& err) {
    std::string p = vfs::normalize(c.sh->cwd, sock);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_agents.find(p);
        if (it != g_agents.end()) return it->second;
    }
    err = std::string("Error connecting to agent: ") +
          (vfs::exists(p) ? "Connection refused" : "No such file or directory");
    return nullptr;
}

std::string agent_request(Agent& a, const std::string& msg) {
    std::lock_guard<std::mutex> lk(a.m);
    if (a.stopped || msg.empty()) return one(kFailure);
    drop_expired(a);
    In r(msg, 1);
    switch ((unsigned char)msg[0]) {
    case kRequestIdentities: {
        std::string o = one(kIdentitiesAnswer);
        if (a.locked) {
            put_u32(o, 0);
            return o;
        }
        put_u32(o, (uint32_t)a.keys.size());
        for (auto& k : a.keys) {
            put_str(o, k.k.pub);
            put_str(o, k.k.comment);
        }
        return o;
    }
    case kSignRequest: {
        std::string blob = r.str(), data = r.str();
        uint32_t flags = r.u32();
        if (!r.ok || a.locked) return one(kFailure);
        for (auto& k : a.keys) {
            if (k.k.pub != blob) continue;
            if (k.confirm) return one(kFailure);   // no one to ask
            std::string algo, sig;
            if (!sign_data(k.k, data, flags, algo, sig)) return one(kFailure);
            std::string sb, o = one(kSignResponse);
            put_str(sb, algo);
            put_str(sb, sig);
            put_str(o, sb);
            return o;
        }
        return one(kFailure);
    }
    case kAddIdentity:
    case kAddIdConstrained: {
        if (a.locked) return one(kFailure);
        AgentKey ak;
        size_t pos = 1;
        if (!agent_key_read(msg, pos, ak.k)) return one(kFailure);
        int64_t life = a.life;
        if ((unsigned char)msg[0] == kAddIdConstrained) {
            In cr(msg, pos);
            while (cr.ok && cr.p < msg.size()) {
                int t = cr.byte();
                if (t == kConstrainLifetime) life = cr.u32();
                else if (t == kConstrainConfirm) ak.confirm = true;
                else return one(kFailure);   // extensions this agent doesn't know
            }
            if (!cr.ok) return one(kFailure);
        }
        if (life > 0) ak.expires = now_ms() + life * 1000;
        std::string algo, sig;
        if (!sign_data(ak.k, "test", 0, algo, sig)) return one(kFailure);   // a key it can't use
        for (auto& k : a.keys)
            if (k.k.pub == ak.k.pub) {
                k = ak;
                return one(kSuccess);
            }
        a.keys.push_back(ak);
        return one(kSuccess);
    }
    case kRemoveIdentity: {
        std::string blob = r.str();
        if (!r.ok || a.locked) return one(kFailure);
        for (size_t i = 0; i < a.keys.size(); i++)
            if (a.keys[i].k.pub == blob) {
                a.keys.erase(a.keys.begin() + (long)i);
                return one(kSuccess);
            }
        return one(kFailure);
    }
    case kRemoveAll:
        if (a.locked) return one(kFailure);
        a.keys.clear();
        return one(kSuccess);
    case kLock: {
        std::string pw = r.str();
        if (!r.ok || a.locked) return one(kFailure);
        a.locked = true;
        a.lock_pass = pw;
        return one(kSuccess);
    }
    case kUnlock: {
        std::string pw = r.str();
        if (!r.ok || !a.locked || pw != a.lock_pass) return one(kFailure);
        a.locked = false;
        a.lock_pass.clear();
        return one(kSuccess);
    }
    default: return one(kFailure);
    }
}

namespace {

// ─── ssh-agent ───────────────────────────────────────────────────────────────

const char* kAgentUsage =
    "usage: ssh-agent [-c | -s] [-Dd] [-a bind_address] [-E fingerprint_hash]\n"
    "                 [-O option] [-P allowed_providers] [-t life]\n"
    "       ssh-agent [-a bind_address] [-E fingerprint_hash] [-O option]\n"
    "                 [-P allowed_providers] [-t life] command [arg ...]\n"
    "       ssh-agent [-c | -s] -k\n";

std::string random_name(size_t n) {
    static const char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    unsigned char b[64];
    platform::random_bytes(b, n);
    std::string s;
    for (size_t i = 0; i < n; i++) s += chars[b[i] % 62];
    return s;
}

int c_ssh_agent(Cmd& c) {
    bool csh = false, sh_style = false, kill = false, foreground = false;
    std::string bind, life_s;
    size_t i = 1;
    for (; i < c.args.size(); i++) {
        const std::string& w = c.args[i];
        if (w == "--") {
            i++;
            break;
        }
        if (w.size() < 2 || w[0] != '-') break;
        for (size_t k = 1; k < w.size(); k++) {
            char o = w[k];
            if (std::string("aEOPt").find(o) != std::string::npos) {
                std::string v;
                if (k + 1 < w.size()) v = w.substr(k + 1);
                else if (i + 1 < c.args.size()) v = c.args[++i];
                else {
                    live_err(c, std::string("option requires an argument -- ") + o + "\n" + kAgentUsage);
                    return 1;
                }
                if (o == 'a') bind = v;
                else if (o == 't') life_s = v;
                k = w.size();
                continue;
            }
            switch (o) {
            case 'c': csh = true; break;
            case 's': sh_style = true; break;
            case 'k': kill = true; break;
            case 'd': case 'D': foreground = true; break;
            default:
                live_err(c, std::string("unknown option -- ") + o + "\n" + kAgentUsage);
                return 1;
            }
        }
    }
    std::vector<std::string> command(c.args.begin() + (long)std::min(i, c.args.size()), c.args.end());
    if (csh && sh_style) {
        live_err(c, kAgentUsage);
        return 1;
    }
    if (!csh && !sh_style) {
        std::string shell = c.sh->get("SHELL");
        csh = shell.size() >= 3 && shell.compare(shell.size() - 3, 3, "csh") == 0;
    }
    if (kill) {
        std::string ps = c.sh->get("SSH_AGENT_PID");
        if (ps.empty()) {
            live_err(c, "SSH_AGENT_PID not set, cannot kill agent\n");
            return 1;
        }
        int pid = atoi(ps.c_str());
        if (pid < 2 || ps.find_first_not_of("0123456789") != std::string::npos) {
            live_err(c, "SSH_AGENT_PID=\"" + ps + "\", which is not a good PID\n");
            return 1;
        }
        if (!stop_daemon(pid)) {
            live_err(c, "kill: No such process\n");
            return 1;
        }
        c.out += csh ? "unsetenv SSH_AUTH_SOCK;\nunsetenv SSH_AGENT_PID;\n" : "unset SSH_AUTH_SOCK;\nunset SSH_AGENT_PID;\n";
        c.out += "echo Agent pid " + ps + " killed;\n";
        return 0;
    }
    long long life = 0;
    if (!life_s.empty() && (life = convtime(life_s)) < 0) {
        live_err(c, "Invalid lifetime\n");
        return 1;
    }
    auto a = std::make_shared<Agent>();
    a->life = life;
    std::weak_ptr<Agent> weak = a;
    a->pid = add_daemon("ssh-agent", [weak] {
        if (auto ag = weak.lock()) stop_agent(ag);
    });
    if (!bind.empty()) {
        a->path = vfs::normalize(c.sh->cwd, bind);
        if (vfs::exists(a->path)) {
            remove_daemon(a->pid);
            live_err(c, "unix_listener: cannot bind to path " + bind + ": Address already in use\n");
            return 1;
        }
    } else {
        std::string tmp = c.sh->get("TMPDIR");
        if (tmp.empty()) tmp = "/tmp";
        a->dir = vfs::normalize(c.sh->cwd, tmp) + "/ssh-" + random_name(12);
        a->path = a->dir + "/agent." + std::to_string(a->pid - 1);
        vfs::mkdirs(a->dir);
    }
    std::string werr;
    if (!vfs::write_file(a->path, "", false, &werr)) {
        remove_daemon(a->pid);
        live_err(c, "unix_listener: cannot bind to path " + a->path + ": " + werr + "\n");
        return 1;
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_agents[a->path] = a;
    }
    std::string pid = std::to_string(a->pid);
    if (!command.empty()) {
        // The command runs with the agent, which goes when it ends.
        std::vector<std::string> argv = {"env", "SSH_AUTH_SOCK=" + a->path, "SSH_AGENT_PID=" + pid};
        argv.insert(argv.end(), command.begin(), command.end());
        int st = c.sh->run_argv(argv, c.in, c.has_in, live_out(c));
        stop_daemon(a->pid);
        return st;
    }
    if (csh) c.out += "setenv SSH_AUTH_SOCK " + a->path + ";\nsetenv SSH_AGENT_PID " + pid + ";\n";
    else c.out += "SSH_AUTH_SOCK=" + a->path + "; export SSH_AUTH_SOCK;\nSSH_AGENT_PID=" + pid + "; export SSH_AGENT_PID;\n";
    c.out += "echo Agent pid " + pid + ";\n";
    if (foreground) {
        // -D and -d: it stays in the foreground until stopped.
        live_out(c);
        std::unique_lock<std::mutex> lk(a->m);
        while (!a->stopped && c.alive()) a->cv.wait_for(lk, std::chrono::milliseconds(200));
        bool was = a->stopped;
        lk.unlock();
        if (!was) stop_daemon(a->pid);
    }
    return 0;
}

// ─── ssh-add ─────────────────────────────────────────────────────────────────

const char* kAddUsage =
    "usage: ssh-add [-cDdKkLlqvXx] [-E fingerprint_hash] [-H hostkey_file]\n"
    "               [-h destination_constraint] [-S provider] [-t life]\n"
    "               [file ...]\n"
    "       ssh-add -s pkcs11\n"
    "       ssh-add -e pkcs11\n"
    "       ssh-add -T pubkey ...\n";

// Passphrases: lines of stdin, as ssh-add reads them when there is no
// terminal, else sshpass or SSH_ASKPASS.
struct Asker {
    Cmd& c;
    size_t pos = 0;
    explicit Asker(Cmd& cmd) : c(cmd) {}
    bool ask(const std::string& prompt, std::string& out) {
        if (c.has_in && c.in) {
            live_err(c, prompt);
            const std::string& in = *c.in;
            if (pos >= in.size()) return false;
            size_t nl = in.find('\n', pos);
            out = in.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            pos = nl == std::string::npos ? in.size() : nl + 1;
            if (!out.empty() && out.back() == '\r') out.pop_back();
            return true;
        }
        PassGiver& g = pass_giver();
        if (g.active && prompt.find(g.prompt) != std::string::npos) {
            out = g.password;
            return true;
        }
        std::string askpass = c.sh->get("SSH_ASKPASS"), req = c.sh->get("SSH_ASKPASS_REQUIRE");
        if (!askpass.empty() && req != "never") {
            std::string o;
            if (c.sh->run_argv({askpass, prompt}, nullptr, false, o) != 0) return false;
            while (!o.empty() && (o.back() == '\n' || o.back() == '\r')) o.pop_back();
            out = o;
            return true;
        }
        live_err(c, prompt);
        return false;
    }
};

struct AddOpts {
    bool quiet = false, confirm = false, md5 = false;
    long long life = -1;
};

std::string key_line(const std::string& blob, const std::string& comment, bool md5) {
    std::string type = blob_type(blob);
    return std::to_string(key_bits(blob)) + " " + (md5 ? fingerprint_md5(blob) : fingerprint_sha256(blob)) + " " +
           (comment.empty() ? "no comment" : comment) + " (" + key_type_label(type) + ")";
}

// Reads one private key file and gives it to the agent: 0 added, 1 not.
int add_file(Cmd& c, Agent& a, const std::string& file, bool given, const AddOpts& o, Asker& asker) {
    std::string vp = vfs::normalize(c.sh->cwd, file), text;
    if (!vfs::read_file(vp, text)) {
        if (given) live_err(c, file + ": No such file or directory\n");
        return 1;
    }
    PrivateKey k;
    bool encrypted = false;
    std::string err;
    KeyLoad l = load_private_key(text, "", true, k, encrypted, err);
    if (l == KeyLoad::bad) {
        live_err(c, "Error loading key \"" + file + "\": " + err + "\n");
        return 1;
    }
    if (l != KeyLoad::ok) {
        std::string prompt = "Enter passphrase for " + file + ": ";
        for (;;) {
            std::string pass;
            if (!asker.ask(prompt, pass) || pass.empty()) return 1;
            l = load_private_key(text, pass, true, k, encrypted, err);
            if (l == KeyLoad::ok) break;
            if (l == KeyLoad::bad) {
                live_err(c, "Error loading key \"" + file + "\": " + err + "\n");
                return 1;
            }
            prompt = "Bad passphrase, try again for " + file + ": ";
        }
    }
    if (k.type.compare(0, 3, "sk-") == 0) {
        live_err(c, "Error loading key \"" + file + "\": security keys (FIDO) are not supported on the console\n");
        return 1;
    }
    if (k.comment.empty()) k.comment = file;
    // The agent protocol's add request, as ssh-add sends it.
    std::string msg = std::string(1, (char)(o.life >= 0 || o.confirm ? kAddIdConstrained : kAddIdentity));
    put_str(msg, k.type);
    msg += k.priv;
    put_str(msg, k.comment);
    if (o.life >= 0) {
        msg += (char)kConstrainLifetime;
        put_u32(msg, (uint32_t)o.life);
    }
    if (o.confirm) msg += (char)kConstrainConfirm;
    if (agent_request(a, msg) != one(kSuccess)) {
        live_err(c, "Could not add identity \"" + file + "\": agent refused operation\n");
        return 1;
    }
    if (!o.quiet) {
        live_err(c, "Identity added: " + file + " (" + k.comment + ")\n");
        if (o.life >= 0) live_err(c, "Lifetime set to " + std::to_string(o.life) + " seconds\n");
        if (o.confirm) live_err(c, "The user must confirm each use of the key\n");
    }
    return 0;
}

int remove_file(Cmd& c, Agent& a, const std::string& file, bool quiet) {
    std::string vp = vfs::normalize(c.sh->cwd, file), text, blob, comment;
    bool from_pub = vfs::read_file(vp + ".pub", text) && public_key_of(text, blob, comment);
    if (!from_pub) {
        if (!vfs::read_file(vp, text)) {
            live_err(c, "Bad key file " + file + ": No such file or directory\n");
            return 1;
        }
        if (!public_key_of(text, blob, comment)) {
            live_err(c, "Bad key file " + file + ": invalid format\n");
            return 1;
        }
    }
    std::string msg = one(kRemoveIdentity);
    put_str(msg, blob);
    if (agent_request(a, msg) != one(kSuccess)) {
        live_err(c, "Could not remove identity \"" + file + "\": agent refused operation\n");
        return 1;
    }
    if (!quiet)
        live_err(c, "Identity removed: " + file + " " + key_type_label(blob_type(blob)) + " (" +
                        (comment.empty() ? "no comment" : comment) + ")\n");
    return 0;
}

int c_ssh_add(Cmd& c) {
    // ssh-add reaches the agent before it reads its options.
    std::string sock = c.sh->get("SSH_AUTH_SOCK"), err;
    if (sock.empty()) {
        live_err(c, "Could not open a connection to your authentication agent.\n");
        return 2;
    }
    auto a = agent_at(c, sock, err);
    if (!a) {
        live_err(c, err + "\n");
        return 2;
    }
    AddOpts o;
    char mode = 0;   // l L D d x X T
    std::vector<std::string> files;
    size_t i = 1;
    for (; i < c.args.size(); i++) {
        const std::string& w = c.args[i];
        if (w == "--") {
            i++;
            break;
        }
        if (w.size() < 2 || w[0] != '-') break;
        for (size_t k = 1; k < w.size(); k++) {
            char f = w[k];
            if (std::string("EHhSset").find(f) != std::string::npos) {
                std::string v;
                if (k + 1 < w.size()) v = w.substr(k + 1);
                else if (i + 1 < c.args.size()) v = c.args[++i];
                else {
                    live_err(c, std::string("option requires an argument -- ") + f + "\n" + kAddUsage);
                    return 1;
                }
                k = w.size();
                if (f == 'E') {
                    if (v != "md5" && v != "sha256") {
                        live_err(c, "Invalid hash algorithm \"" + v + "\"\n");
                        return 1;
                    }
                    o.md5 = v == "md5";
                } else if (f == 't') {
                    if ((o.life = convtime(v)) < 0) {
                        live_err(c, "Invalid lifetime\n");
                        return 1;
                    }
                } else if (f == 's' || f == 'e') {
                    live_err(c, "ssh-add: PKCS#11 providers are not supported on the console\n");
                    return 1;
                }
                continue;
            }
            switch (f) {
            case 'l': case 'L': case 'D': case 'd': case 'x': case 'X': case 'T': mode = f; break;
            case 'q': o.quiet = true; break;
            case 'c': o.confirm = true; break;
            case 'k': case 'v': break;
            case 'K':
                live_err(c, "ssh-add: security keys (FIDO) are not supported on the console\n");
                return 1;
            default:
                live_err(c, std::string("unknown option -- ") + f + "\n" + kAddUsage);
                return 1;
            }
        }
    }
    files.assign(c.args.begin() + (long)std::min(i, c.args.size()), c.args.end());
    Asker asker(c);
    if (mode == 'l' || mode == 'L') {
        std::string ans = agent_request(*a, one(kRequestIdentities));
        In r(ans, 1);
        uint32_t n = r.u32();
        if (!r.ok || n == 0) {
            c.out += "The agent has no identities.\n";
            return 1;
        }
        for (uint32_t k = 0; k < n && r.ok; k++) {
            std::string blob = r.str(), comment = r.str();
            if (mode == 'l') c.out += key_line(blob, comment, o.md5) + "\n";
            else c.out += blob_type(blob) + " " + base64_encode(blob) + " " + comment + "\n";
        }
        return 0;
    }
    if (mode == 'D') {
        if (agent_request(*a, one(kRemoveAll)) != one(kSuccess)) {
            live_err(c, "Failed to remove all identities.\n");
            return 1;
        }
        if (!o.quiet) live_err(c, "All identities removed.\n");
        return 0;
    }
    if (mode == 'x' || mode == 'X') {
        std::string p1, p2;
        if (!asker.ask("Enter lock password: ", p1)) return 1;
        if (mode == 'x') {
            if (!asker.ask("Again: ", p2)) return 1;
            if (p1 != p2) {
                live_err(c, "Passwords do not match.\n");
                return 1;
            }
        }
        std::string msg = one(mode == 'x' ? kLock : kUnlock);
        put_str(msg, p1);
        bool ok = agent_request(*a, msg) == one(kSuccess);
        if (!ok) {
            live_err(c, std::string("Failed to ") + (mode == 'x' ? "lock" : "unlock") + " agent: agent refused operation\n");
            return 1;
        }
        live_err(c, mode == 'x' ? "Agent locked.\n" : "Agent unlocked.\n");
        return 0;
    }
    if (mode == 'T') {
        // Each public key: the agent signs with it, and the signature checks out.
        int st = 0;
        for (auto& f : files) {
            std::string text, blob, comment;
            if (!vfs::read_file(vfs::normalize(c.sh->cwd, f), text) || !public_key_of(text, blob, comment)) {
                live_err(c, "load " + f + ": No such file or directory\n");
                st = 1;
                continue;
            }
            unsigned char nonce[32];
            platform::random_bytes(nonce, sizeof nonce);
            std::string data((const char*)nonce, sizeof nonce);
            std::string msg = one(kSignRequest);
            put_str(msg, blob);
            put_str(msg, data);
            put_u32(msg, blob_type(blob) == "ssh-rsa" ? 4 : 0);
            std::string ans = agent_request(*a, msg);
            In r(ans, 1);
            std::string sb = r.str();
            In sr(sb, 0);
            std::string algo = sr.str(), sig = sr.str();
            if ((unsigned char)ans[0] != kSignResponse || !r.ok || !sr.ok) {
                live_err(c, "Signing failed for " + f + ": agent refused operation\n");
                st = 1;
            } else if (!verify_sig(blob, data, algo, sig)) {
                live_err(c, "Signature verification failed for " + f + ": incorrect signature\n");
                st = 1;
            }
        }
        return st;
    }
    if (mode == 'd') {
        if (files.empty()) {
            for (const char* n : {"id_rsa", "id_ecdsa", "id_ecdsa_sk", "id_ed25519", "id_ed25519_sk", "id_xmss", "id_dsa"}) {
                std::string p = home_dir(c) + "/.ssh/" + n;
                if (vfs::exists(p) || vfs::exists(p + ".pub")) files.push_back(p);
            }
        }
        int st = 0;
        for (auto& f : files) st |= remove_file(c, *a, f, o.quiet);
        return st;
    }
    int st = 0;
    if (files.empty()) {
        // The default keys that are there.
        bool any = false;
        for (const char* n : {"id_rsa", "id_ecdsa", "id_ecdsa_sk", "id_ed25519", "id_ed25519_sk", "id_xmss", "id_dsa"}) {
            std::string p = home_dir(c) + "/.ssh/" + n;
            if (!vfs::exists(p)) continue;
            any = true;
            st |= add_file(c, *a, p, false, o, asker);
        }
        return any ? st : 1;
    }
    for (auto& f : files) st |= add_file(c, *a, f, true, o, asker);
    return st;
}

}  // namespace

void agent_builtins(std::map<std::string, Builtin>& m) {
    m["ssh-agent"] = c_ssh_agent;
    m["ssh-add"] = c_ssh_add;
}

}  // namespace oc::nxsh::ssh
