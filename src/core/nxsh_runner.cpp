// nxsh_runner.cpp — `runner`: a command on the PC paired with the console
// (runner.hpp), in its copy of the current folder, which is synced both ways
// around it. With no command, the paired PCs.
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "runner.hpp"
#include "util.hpp"

namespace oc::nxsh {

int c_runner(Cmd& c) {
    runner::Hub& hub = runner::hub();
    size_t i = 1;
    runner::Hub::Run r;
    for (; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "--") {
            i++;
            break;
        }
        if (a == "-n" || a == "--no-sync") r.sync = false;
        else if (a == "--install" && i + 1 < c.args.size()) r.install = c.args[++i];
        else if (a.size() > 1 && a[0] == '-') return c.fail("unknown option " + a + "\nUsage: runner [-n] [--install FILE.nro] [--] COMMAND...", 2);
        else break;
    }
    if (i >= c.args.size()) {
        auto pcs = hub.list();
        if (pcs.empty()) {
            c.out += "No PC is paired. On the PC, run: opencodenx runner CODE (the code in Settings › Phone & PC)\n";
            return 1;
        }
        for (const auto& p : pcs)
            c.out += p.name + (p.connected ? "  connected  " + p.os + "  " + p.workspace : "  not connected, last seen " + relative_time(p.last_seen)) + "\n";
        return hub.connected() ? 0 : 1;
    }
    if (!hub.connected()) return c.fail("no PC is connected: run `opencodenx runner` on it");
    // One word is a script as it is (runner 'make && ls'); more are quoted.
    if (i + 1 == c.args.size()) r.command = c.args[i];
    else
        for (; i < c.args.size(); i++) r.command += (r.command.empty() ? "" : " ") + shell_quote(c.args[i]);
    r.folder = r.dir = c.path(".");
    r.timeout_ms = 3600000;
    r.cancelled = [&] { return !c.alive(); };
    r.before_change = [&](const std::string& vp) { c.before_write(vp); };
    r.on_output = [&](const std::string& chunk) {
        live_out(c) += chunk;
        c.flush();
    };
    hub.run(r);
    std::string notes = r.notes();
    if (r.folder == "/" && r.sync) notes.clear();   // asked from the root: no news there
    if (!notes.empty()) live_err(c, notes + "\n");
    if (!r.exec.error.empty()) return c.fail(r.exec.error, r.exec.code > 0 ? r.exec.code : 1);
    return r.exec.code;
}

}  // namespace oc::nxsh
