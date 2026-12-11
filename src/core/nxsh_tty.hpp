// nxsh_tty.hpp — a terminal for nxsh: the keyboard and screen of a person at
// the WebUI's terminal panel (or at a terminal on the host), and the
// interactive shell that runs on it. See nxsh_tty.cpp.
#pragma once
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "nxsh.hpp"

namespace oc::nxsh {

class Tty {
public:
    using Writer = std::function<void(const std::string&)>;
    explicit Tty(Writer w, int rows = 24, int cols = 80);

    // ── The terminal's side ──
    void input(const std::string& bytes);   // keys typed, text pasted
    void resize(int rows, int cols);
    void hangup();                           // the terminal went away

    // ── The program's side ──
    // Output. Cooked, a \n goes out as \r\n (the line discipline's onlcr).
    void write(const std::string& s);
    // What was typed, waiting up to timeout_ms (-1: until something comes).
    // False on timeout, or once hung up with nothing left.
    bool read(std::string& out, int timeout_ms);
    // Puts back what a program read but didn't use (typeahead).
    void unread(const std::string& bytes);
    bool hung_up() const;
    int rows() const;
    int cols() const;
    unsigned resizes() const;   // bumped on every change of size
    // Raw: every key goes to the program as typed (ssh with a terminal on
    // the far side) and output goes out as it is. Cooked (the default): ^C
    // stops the command running.
    void set_raw(bool raw);
    bool raw() const;
    // ^C typed while a command runs (Options::cancel of the shell).
    std::atomic<bool> interrupted{false};

    // A line typed with editing: the shell's prompt, `read`, passwords.
    struct LineOpts {
        bool echo = true;                             // false: passwords
        std::vector<std::string>* history = nullptr;  // up, down and ^R go through it
        // Tab: the words that could stand at the cursor, and where the word
        // being completed starts.
        std::function<std::vector<std::string>(const std::string& line, size_t pos, size_t& start)> complete;
    };
    // False on ^D at an empty line or a hang-up. ^C gives "" and *intr.
    bool read_line(const std::string& prompt, std::string& line, const LineOpts& o, bool* intr = nullptr);
    // read -n: up to n characters as they are typed, or to delim. False on
    // a hang-up or ^D with nothing read; ^C sets *intr.
    bool read_chars(size_t n, char delim, bool echo, std::string& out, bool* intr = nullptr);

private:
    friend struct ReadingKeys;
    Writer w_;
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::string in_;
    bool hung_ = false, raw_ = false;
    int reading_ = 0;   // a program reads the keyboard itself: ^C is a key
    int rows_, cols_;
    unsigned resizes_ = 0;
    std::mutex wm_;
    bool last_cr_ = false;
};

// The interactive shell, as bash is at a terminal: PS1 and PS2, lines edited
// with history (kept in ~/.bash_history), ~/.bashrc, ^C stopping the
// command running, background jobs reported when they end, `exit` or ^D to
// leave. Returns the exit status. It runs on the calling thread, whose stack
// must be Options::stack_size bytes (1 MB when 0). With a command, that runs
// once on the terminal instead (as bash -c) and its status is returned.
int interactive(Tty& tty, const Options& opt, const std::string& command = std::string());

}  // namespace oc::nxsh
