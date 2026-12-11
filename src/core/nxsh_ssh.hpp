// nxsh_ssh.hpp — the SSH client that ssh, scp, sftp, ssh-keyscan and
// ssh-copy-id share (src/core/nxsh_ssh.cpp), and the key formats ssh-keygen
// writes (src/core/nxsh_sshkey.cpp). On libssh2 (src/third_party/libssh2)
// and Mbed TLS.
#pragma once
#include <libssh2.h>
#include <libssh2_sftp.h>

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "nxsh.hpp"

namespace oc::nxsh::ssh {

// Thrown when the command is cancelled or runs out of time.
struct Stop {};

// ssh_config options, as ssh reads them: the command line first, then the
// config file's blocks that match; the first value given for an option wins
// (IdentityFile, CertificateFile, SendEnv and the forwardings add up).
struct Config {
    std::map<std::string, std::vector<std::string>> v;   // lower-case keyword → values
    bool has(const std::string& key) const { return v.count(key) > 0; }
    std::string get(const std::string& key, const std::string& def = "") const;
    const std::vector<std::string>& all(const std::string& key) const;
    void put(const std::string& key, const std::vector<std::string>& values);   // unless already set
};

// "Keyword=value" or "Keyword value" (-o). False, with ssh's message in err,
// for an option ssh doesn't know or a bad value.
bool parse_option(Config& cfg, const std::string& text, std::string& err);

// A destination: [user@]host[:path] or scheme://[user@]host[:port][/path].
struct Dest {
    std::string user, host, path;
    int port = -1;
    bool has_path = false;
};
bool parse_uri(const std::string& s, const std::string& scheme, Dest& d);
// scp/sftp's host:path (false: a local path).
bool parse_remote(const std::string& s, Dest& d);

// What ssh's options say, for one connection.
struct Settings {
    std::string prog = "ssh";        // in messages
    Config cfg;                      // command line options (-o, -p, -l, -i, ...)
    std::string config_file;         // -F ("none": no file)
    int verbose = 0;                 // -v -vv -vvv
    bool quiet = false;              // -q
};

class Client {
public:
    Client(Cmd& c, const Settings& st);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    // Reads the config file for the host as given, and works out the name to
    // connect to, the user and the port. False (message printed) on a bad
    // config file.
    bool configure(const std::string& host, const std::string& user, int port);
    // Connects, checks the host key and logs in. False with ssh's message
    // printed (the command then exits 255).
    bool open();
    // Connects and exchanges keys only (ssh-keyscan); open() goes on from here.
    bool handshake();
    // A session channel, or null with the message printed.
    LIBSSH2_CHANNEL* channel();
    // An SFTP session, or null with sftp's message printed.
    LIBSSH2_SFTP* sftp();

    // libssh2 in non-blocking mode: f() again while it says EAGAIN, waiting
    // for the socket in between (and seeing a cancel).
    template <class F>
    auto call(F f) -> decltype(f()) {
        for (;;) {
            auto rc = f();
            if (rc != LIBSSH2_ERROR_EAGAIN) return rc;
            wait_socket();
        }
    }
    template <class F>
    auto call_ptr(F f) -> decltype(f()) {
        for (;;) {
            auto p = f();
            if (p || libssh2_session_last_errno(s) != LIBSSH2_ERROR_EAGAIN) return p;
            wait_socket();
        }
    }
    void wait_socket(int max_ms = -1);   // throws Stop
    std::string last_error();
    void debug(int level, const std::string& msg);   // -v lines on stderr
    void say(const std::string& msg);                // stderr, unless -q
    void error(const std::string& msg);              // stderr

    Cmd& c;
    Settings st;
    Config cfg;                  // everything: command line and config file
    LIBSSH2_SESSION* s = nullptr;
    int fd = -1;
    std::string host;            // as given (known_hosts, messages)
    std::string hostname;        // to connect to
    std::string user;
    int port = 22;
    std::string ip;              // the address connected to
    std::string password;        // from sshpass or SSH_ASKPASS, once asked
    bool have_password = false;
    // ProxyJump (or a ProxyCommand of ssh -W): the host in between, and its
    // channel to this one, which this session runs over.
    // Agent forwarding (-A): the agent the server's channels reach, and the
    // auth-agent channels it has opened, for the Forwarder to serve.
    std::string forward_agent;
    std::vector<LIBSSH2_CHANNEL*> agent_channels;
    std::unique_ptr<Client> jump;
    LIBSSH2_CHANNEL* tunnel = nullptr;
    int peer_port = 22;          // in messages: "UNKNOWN port 65535" through a proxy
    int hops = 0;                // jump hosts below the command's own connection
    // A channel to host:port from the server (ssh -W, ProxyJump, -L, -D),
    // or null with OpenSSH's message printed ("channel 1: open failed: ...").
    LIBSSH2_CHANNEL* forward(const std::string& to_host, int to_port, int channel_no = 0,
                             const std::string& from_host = "127.0.0.1", int from_port = 65535);

private:
    bool read_config(const std::string& vpath, bool user_file, int depth);
    bool connect_transport();
    bool via_jump(const Settings& js, const Dest& d, const std::string& to_host, int to_port);
    bool proxy_command(const std::string& spec);
    int tcp_to(const std::string& h, int p, std::string& addr, int& err, std::string& why);
    bool tcp_connect();
    bool own_fd = true;
    std::string auth_where() const;   // "([ip]:port)", or "(via proxy)"
    bool check_host_key();
    bool authenticate();
    // The agent's keys (IdentityAgent, SSH_AUTH_SOCK): true once logged in
    // with one; tried gets the keys offered.
    bool agent_auth(const std::vector<std::string>& only, std::vector<std::string>& tried);
    // A password, passphrase or (echo) a yes/no: from sshpass, the terminal or SSH_ASKPASS.
    bool ask(const std::string& prompt, bool passphrase, std::string& answer, bool echo = false);
    std::vector<std::string> known_files() const;
    friend void kbd_callback(const char*, int, const char*, int, int, const LIBSSH2_USERAUTH_KBDINT_PROMPT*,
                             LIBSSH2_USERAUTH_KBDINT_RESPONSE*, void**);
};

// ─── Port forwarding (src/core/nxsh_sshfwd.cpp) ──────────────────────────────

// One -L, -R or -D: [bind:]port:host:hostport, or [bind:]port for -D and
// a remote SOCKS proxy (-R port).
struct Forward {
    char kind = 'L';        // 'L', 'R' or 'D'
    std::string bind;       // "" (all), "*", "localhost" or an address
    bool bind_given = false;
    int port = 0;
    std::string host;       // where to: empty for -D and a remote SOCKS proxy
    int hostport = 0;
    bool path = false;      // a Unix-domain socket, which isn't forwarded here
    std::string spec;       // as written
};
// False for a bad specification ("Bad local forwarding specification").
bool parse_forward(char kind, const std::string& spec, Forward& f);
// The line ssh -G prints: "localforward 8000 [host]:22".
std::string forward_text(const Forward& f);
// LocalForward, RemoteForward and DynamicForward from a config file or -o:
// their one or two words as one specification, or false with ssh's message.
bool forward_option(const std::string& key, const std::vector<std::string>& args, std::string& value,
                    std::string& err);

// Serves the forwards of one connection from ssh's loop: local listeners
// (-L, -D), the server's (-R), and the connections going through them.
class Forwarder {
public:
    explicit Forwarder(Client& cl);
    ~Forwarder();
    Forwarder(const Forwarder&) = delete;
    Forwarder& operator=(const Forwarder&) = delete;
    // Listens here and asks the server to listen. False when one fails and
    // ExitOnForwardFailure is on (messages printed either way).
    bool start(const std::vector<Forward>& list, bool session_channel);
    bool active() const;      // listeners or connections to serve
    bool busy() const;        // connections still open
    bool pump();              // one round; true when something moved
    void wait(int max_ms);    // the ssh socket and the local ones; throws Stop
    bool lost = false;        // the connection to the server is gone
    int session_no = 0;       // the session channel's number in messages
    struct Listener;
    struct Relay;

private:
    Client& cl;
    std::vector<std::unique_ptr<Listener>> listeners;
    std::vector<std::unique_ptr<Relay>> relays;
    std::set<int> used;                     // channel numbers, as ssh hands them out
    std::vector<LIBSSH2_CHANNEL*> closing;  // freed once the server has closed them too
    int take_no();
    bool listen_local(const Forward& f, bool gateway);
    bool listen_remote(const Forward& f, bool exit_fail);
    void close_relay(Relay& r);
    bool accept_local(Listener& l);
    bool accept_remote(Listener& l);
    bool socks_step(Relay& r);
    bool agent_step(Relay& r);
    bool ch_write_all(LIBSSH2_CHANNEL* ch, const std::string& data);
    bool move(Relay& r);
};

// ─── Keys in memory (src/core/nxsh_sshkey.cpp) ───────────────────────────────

// A private key: its type, public key blob, the private fields as OpenSSH's
// format and the agent protocol carry them after the type, and comment.
struct PrivateKey {
    std::string type, pub, priv, comment;
};
enum class KeyLoad { ok, need_pass, wrong_pass, bad };
// A private key file's text (OpenSSH's format, PEM or PKCS#8); err says why
// not ("invalid format", ...). encrypted: it has a passphrase.
KeyLoad load_private_key(const std::string& text, const std::string& pass, bool have_pass, PrivateKey& k,
                         bool& encrypted, std::string& err);
// The public key of a .pub file or a private key file (without its
// passphrase); the comment when the file says it.
bool public_key_of(const std::string& text, std::string& blob, std::string& comment);
// The key of an agent's add request (type, private fields, comment) at pos.
bool agent_key_read(const std::string& msg, size_t& pos, PrivateKey& k);
// Signs data as ssh does: the algorithm name and the signature. flags are the
// agent protocol's (2: rsa-sha2-256, 4: rsa-sha2-512). False for keys this
// can't sign with (DSA, security keys).
bool sign_data(const PrivateKey& k, const std::string& data, uint32_t flags, std::string& algo, std::string& sig);
// Checks a signature sign_data made against the public key blob.
bool verify_sig(const std::string& blob, const std::string& data, const std::string& algo, const std::string& sig);

// ─── ssh-agent (src/core/nxsh_sshagent.cpp) ──────────────────────────────────

// Agents live in the app, found by the path SSH_AUTH_SOCK names.
struct Agent;
// The agent at a socket path, or null with ssh-add's message in err
// ("Error connecting to agent: No such file or directory").
std::shared_ptr<Agent> agent_at(Cmd& c, const std::string& sock, std::string& err);
// One request of the agent protocol (the message without its length) and
// the agent's answer, for ssh, ssh-add and forwarded agents (-A).
std::string agent_request(Agent& a, const std::string& msg);
// The socket ssh's IdentityAgent (or ForwardAgent) setting names: "" for none.
std::string agent_socket(Cmd& c, const std::string& setting);
void agent_builtins(std::map<std::string, Builtin>& m);   // ssh-agent, ssh-add

// SHA256:base64 (no padding) of a key blob, as ssh prints fingerprints.
std::string fingerprint_sha256(const std::string& blob);
std::string fingerprint_md5(const std::string& blob);   // MD5:aa:bb:...
// ssh's name for a key type: "ED25519", "ECDSA", "RSA".
std::string key_type_label(const std::string& type);
// The drunken bishop picture ssh-keygen and VisualHostKey draw.
std::string randomart(const std::string& digest, const std::string& title, const std::string& hash_name);
// The bits of a public key blob (256, 384, 521, 3072 ...); 0 if unknown.
int key_bits(const std::string& blob);
std::string blob_type(const std::string& blob);   // "ssh-ed25519", ...

// A known_hosts host field matches a name ("[host]:port" for other ports):
// patterns, negations and hashed (|1|salt|hash) entries.
bool known_host_matches(const std::string& field, const std::string& name);
std::string known_host_name(const std::string& host, int port);
std::string hash_known_host(const std::string& name);   // |1|salt|hash

// "host:port" or "[host]:port" (ssh -W, -L and the like); false if neither.
bool parse_host_port(const std::string& s, std::string& host, int& port);

// The user's name on the console, as ssh takes it for the remote one.
std::string local_user(Cmd& c);
std::string home_dir(Cmd& c);   // $HOME (virtual path)

// The password sshpass gives the command it runs, and the prompt it answers
// (default "assword").
struct PassGiver {
    bool active = false;
    std::string password;
    std::string prompt = "assword";
};
PassGiver& pass_giver();   // this thread's

}  // namespace oc::nxsh::ssh
