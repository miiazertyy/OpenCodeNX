// console_ctl.hpp: the app's side of the OpenCodeNX sysmodule (ocnxd in the code), console control
// (sysmodule/). Installs and switches it, and talks to it.
#pragma once

#include <atomic>
#include <string>

#include "json.hpp"

namespace oc {

class Engine;

namespace console {

constexpr uint64_t kProgramId = 0x420000000000C0DEull;
constexpr const char* kProgramDir = "/atmosphere/contents/420000000000C0DE";
// Where nx-ovlloader's menus (the Tesla menu, Ultrahand) look for overlays.
constexpr const char* kOverlayDir = "/switch/.overlays";
// The chat agent (agentd/): a program the sysmodule starts while the app is
// closed. No boot flag: it isn't a system module.
constexpr uint64_t kAgentId = 0x420000000000C0DFull;
constexpr const char* kAgentDir = "/atmosphere/contents/420000000000C0DF";
constexpr int kPort = 4097;

// Where ocnxd answers: OCNXD_URL / OCNXD_TOKEN, or opencodenx.json's
// "console": {"url", "token"} (a console on the network, from a PC), or
// this console's own (console-control.json).
struct Target {
    std::string base, token;
    bool local = false;
    Engine* engine = nullptr;   // local: to say why it doesn't answer
    // local: the sysmodule's address and port, and whether it also listens
    // on the local network (then the console's own address is tried too)
    std::string host;
    int port = 0;
    bool lan = false;
    const std::atomic<bool>* cancel = nullptr;   // set: stop waiting for the answer
};
bool target(Engine& e, Target& t, std::string& err);

struct Reply {
    long status = 0;
    std::string body, type, error;  // error: no answer at all
    std::string cause;              // then what the connection got (a timeout, refused...)
    Json json;
    bool ok() const { return error.empty() && status == 200; }
    std::string message() const;    // the error to show for a failed call
};
Reply call(const Target& t, const std::string& method, const std::string& path,
           const std::string& body = "", long timeout_sec = 30);
// The virtual controller is plugged in while a session uses it: the console
// tool says when one does (pad_used, before its input), and the engine when
// it turns to something else or waits for the user (pad_elsewhere: it stays
// a moment longer) and when its turn is over (pad_done; stopped: the user
// stopped it, so it goes even if the agent asked for it to stay). Sessions
// that never pressed anything cost nothing.
void pad_used(const std::string& session);
void pad_elsewhere(Engine& e, const std::string& session);
void pad_done(Engine& e, const std::string& session, bool stopped);
// A connection to ocnxd for a WebSocket (the live controller and picture):
// sends the upgrade request for path with the token and ws_key, and returns
// the socket (blocking) with ocnxd's answer still unread; -1 and err when
// it can't connect.
int open_websocket(const Target& t, const std::string& path, const std::string& ws_key, std::string& err);

// {installed, boot, enabled, lan, port, running, version, token, remote, url}
Json state(Engine& e);
// Installs the bundled sysmodule (when this build carries it), writes
// console-control.json with a token, sets it to start at boot and starts it.
bool enable(Engine& e, bool lan, std::string& err);
// The menus' language and its texts, where the overlay reads them.
void share_language(Engine& e);
// Stops it and keeps it from starting at boot (the token stays).
bool disable(Engine& e, std::string& err);
// At the app's start on the console: turns console control on the first
// time (it is on by default), and brings the installed sysmodule up to date
// with the one this build carries. Leaves it off if it was turned off.
void startup(Engine& e);
// The Web UI's port, shared with the sysmodule: it answers there while the
// app is closed (with the Web UI's settings, written by sync_web). The app
// asks for the port when it opens, and gives it back when it closes.
void sync_web(Engine& e);
// by_agent: the chat agent asks (the sysmodule stops it when the app asks).
bool release_web(Engine& e, bool by_agent = false);
void return_web(Engine& e);
// The chat agent, still running while the sysmodule doesn't answer (it
// stopped or crashed meanwhile): told to save its sessions and quit, then
// ended. It holds the WebUI's port and system memory the sysmodule needs.
// True if it isn't running any more.
bool stop_agent(Engine& e);
// Why this console's sysmodule doesn't answer, in a sentence: not
// installed, not running (the console's error when the app started it, or
// its crash report), or running without answering (the last line of its
// log). "" when there is nothing to say.
std::string diagnose(Engine& e);
// Stops it and starts it again (installing this build's copy first).
bool restart(Engine& e, std::string& err);
// The sysmodule's key (console-control.json), "" with console control off:
// the headless agent takes orders from the sysmodule with it.
std::string control_token(Engine& e);

}  // namespace console
}  // namespace oc
