// server.hpp — the embedded HTTP server: an OpenCode-style REST API plus an
// SSE event stream, and the WebUI (a phone/PC browser becomes a big keyboard
// and screen for the console). Plain BSD sockets: works on the Switch (libnx)
// and on the host.
#pragma once
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "core/claude_oauth.hpp"
#include "core/json.hpp"

namespace oc {

class Engine;

// A phone or PC that signed in by scanning the console's QR code.
struct PairedDevice {
    std::string id, name, token_hash;
    int64_t created = 0, last_seen = 0;
};

class Server {
public:
    explicit Server(Engine& engine) : engine_(engine) {}
    ~Server();
    // Starts listening on a background thread. False if the port is taken.
    bool start(int port, const std::string& password, std::string* err = nullptr);
    void stop() { stop(true); }
    // give_back: the OpenCodeNX sysmodule answers on the port from now (false
    // when the app is about to take it).
    void stop(bool give_back);
    bool running() const { return running_; }
    int port() const { return port_; }
    // The port asked for: port() is another one when that was taken.
    int wanted_port() const { return wanted_port_; }
    std::string url() const;   // http://<ip>:<port>/
    // Where the server says what happened to its port (it stopped working,
    // and was opened again): agentd.log for the chat agent, server.log for
    // the app. Unset: nowhere.
    std::function<void(const std::string&)> note;
    // Tests: the next test_fail_accepts accept() calls fail with
    // test_accept_errno (-1: all of them, until set to 0).
    std::atomic<int> test_fail_accepts{0}, test_accept_errno{ECONNABORTED};

    // ── Pairing ──
    // With a password or pairing on, a browser needs to sign in. Scanning the
    // QR code (pair_url) signs it in with a one-time code; the device then
    // keeps a token. Paired devices are saved in <data>/devices.json.
    bool auth_required() const;
    std::string pairing_code();                 // e.g. "7KQ4-M2XD", renewed after use or 10 minutes
    // With sign-in on, OpenCode's own pairing link, url() + auth/connect/CODE
    // [?extra]: OpenCode's phone app takes it pasted, and a browser that
    // opens it goes on to the WebUI signed in. Without, url()[#extra].
    std::string pair_url(const std::string& extra = "");
    // What OpenCode's phone app scans, as in `opencode pair`'s QR code:
    // {"code": the pairing code, "urls": [this server]}.
    std::string app_pair_payload();
    // Trades a code for a device token; "" when the code is wrong.
    std::string pair(const std::string& code, const std::string& device_name);
    void renew_pairing_code();
    std::vector<PairedDevice> devices();
    bool remove_device(const std::string& id);
    bool token_valid(const std::string& token);
    // The in-game overlay's token for this run: the server gives it to ocnxd
    // (console control) with its address, and the overlay signs in with it.
    const std::string& overlay_token() const { return overlay_token_; }
    // A PC running `opencodenx runner` pairs with the same code (core/runner.hpp).
    Json pair_runner(const Json& body, std::string* err);

    // The report for help (core/report.hpp) for a phone that scans the
    // app's QR code: url() + "report.zip?key=...", the key good for 15
    // minutes. GET /report.zip makes the report afresh and sends it.
    std::string report_link();

    // ── Allowing a browser from the console ──
    // A browser that isn't signed in asks (POST /pair/ask) and waits; the
    // console shows each request once (next_ask) and answers it (answer_ask).
    // Allowed, the browser gets a device token as with a code.
    struct Ask {
        std::string id, name, ip;
        int64_t created = 0;
        int state = 0;   // 0 waiting, 1 allowed, 2 denied
        std::string token;
        bool shown = false;
    };
    bool next_ask(Ask& out);
    bool ask_waiting(const std::string& id);
    void answer_ask(const std::string& id, bool allow);
    std::string ask(const std::string& name, const std::string& ip, std::string* err);   // the request's id
    Json ask_state(const std::string& id);

    // ── The headless agent (server/agentd.cpp) ──
    // While the app is closed, the OpenCodeNX sysmodule starts it to keep the
    // WebUI's chat going: it serves this API on the same port, quits when
    // nothing uses it, and lets go of the port when the app opens.
    void set_agentd(bool on) { agentd_ = on; }
    bool agentd() const { return agentd_; }
    int64_t last_request_ms() const { return last_request_ms_; }
    // The last request that did something (not GET or HEAD): a message, an
    // answer, a new session...
    int64_t last_action_ms() const { return last_action_ms_; }
    int open_connections() const { return connections_; }
    // 0: keep going; 1: quit and give the port back; 2: quit, the app takes it.
    int quit_requested() const { return quit_; }

private:
    void accept_loop(int listen_fd);
    bool agentd_ = false;
    std::atomic<int64_t> last_request_ms_{0}, last_action_ms_{0};
    std::atomic<int> quit_{0};
    void handle(int fd);
    void api_events(int fd, const std::string& query);   // GET /api/event (api_v2.hpp)
    void load_devices();   // with pair_mu_ held
    void save_devices();   // with pair_mu_ held

    std::mutex pair_mu_;
    std::string pair_code_;
    int64_t pair_code_ms_ = 0;
    int pair_failures_ = 0;
    std::vector<PairedDevice> devices_;
    std::vector<Ask> asks_;   // with pair_mu_ held
    std::string add_device(const std::string& name);   // with pair_mu_ held; the token
    bool devices_loaded_ = false;
    int64_t devices_saved_ms_ = 0;
    // OpenRouter sign-in in progress: state → {PKCE verifier, started}.
    std::map<std::string, std::pair<std::string, int64_t>> oauth_;

    Engine& engine_;
    int listen_fd_ = -1;
    int udp_fd_ = -1;   // answers PCs looking for the console (runner_client.cpp)
    std::atomic<int> port_{0};
    int wanted_port_ = 0;
    std::string password_;
    std::mutex report_mu_;
    std::string report_key_;
    int64_t report_key_until_ = 0;
    std::atomic<bool> running_{false};
    std::atomic<bool> accepting_{false};   // the accept thread is still running
    bool no_thread_said_ = false;            // the accept thread logged that no thread could be made
    std::atomic<int> connections_{0};
    std::string overlay_token_;
    std::atomic<bool> announcing_{false};   // the thread that tells ocnxd where this server is
    // A socket on the wanted port, once it's free again: the accept thread
    // moves to it.
    std::atomic<int> swap_fd_{-1};
    void announce_loop();
public:
    // The chat agent's main loop calls this a few times a second in place
    // of the announcing thread (set_agentd: one thread fewer).
    void announce_tick();
private:
    std::string announce_said_;
    int64_t announce_next_ = 0, announce_reclaim_ = 0;
    void announce_gone(const std::string& said);

    // Pending claude.ai logins started from the WebUI, one per provider.
    // The timestamp lets a stale one (user walked away) be replaced.
    std::mutex login_mu_;
    std::map<std::string, std::pair<claude::LoginStart, int64_t>> pending_login_;
};

}  // namespace oc
