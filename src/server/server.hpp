// server.hpp — the embedded HTTP server: an opencode-style REST API plus an
// SSE event stream, and the WebUI (a phone/PC browser becomes a big keyboard
// and screen for the console). Plain BSD sockets: works on the Switch (libnx)
// and on the host.
#pragma once
#include <atomic>
#include <string>

namespace oc {

class Engine;

class Server {
public:
    explicit Server(Engine& engine) : engine_(engine) {}
    ~Server();
    // Starts listening on a background thread. False if the port is taken.
    bool start(int port, const std::string& password, std::string* err = nullptr);
    void stop();
    bool running() const { return running_; }
    int port() const { return port_; }
    std::string url() const;   // http://<ip>:<port>/

private:
    void accept_loop();
    void handle(int fd);

    Engine& engine_;
    int listen_fd_ = -1;
    int port_ = 0;
    std::string password_;
    std::atomic<bool> running_{false};
    std::atomic<int> connections_{0};
};

}  // namespace oc
