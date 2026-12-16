// ftp_server.hpp — an FTP server for the SD card, turned on from the menu
// (+ › FTP server). Passive (PASV, EPSV) and active (PORT, EPRT) data
// connections, resumed transfers (REST), MLSD/MLST, SIZE, MDTM and MFMT, so
// FileZilla, WinSCP, Windows Explorer, macOS Finder and curl all work. Only the
// SD card is served: the system's own places (/@nand, /@saves) stay out.
#pragma once
#include <atomic>
#include <mutex>
#include <set>
#include <string>

namespace oc::ftp {

struct Options {
    int port = 5000;
    std::string user;       // empty: any name
    std::string password;   // empty: anyone may sign in
    std::string root = "/"; // the folder shown as "/"
};

class Server {
public:
    Server() = default;
    ~Server();
    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;

    bool start(const Options& opt, std::string* err);
    // Closes every connection and waits for their threads.
    void stop();
    bool running() const { return running_.load(); }
    int port() const { return opt_.port; }
    int clients() const { return clients_.load(); }
    // "ftp://192.168.1.20:5000"
    std::string url() const;

    // Used by the connections.
    struct Conn;
    void serve(int fd);

private:
    Options opt_;
    std::atomic<bool> running_{false};
    std::atomic<int> clients_{0};
    std::atomic<int> threads_{0};
    int listen_fd_ = -1;
    std::mutex mu_;
    std::set<int> fds_;   // open sockets, closed by stop()
    void accept_loop(int lfd);
    void track(int fd);
    void untrack(int fd);
    friend struct Conn;
};

// The app's server, for the menu's switch.
Server& shared();

}  // namespace oc::ftp
