// nxsh_ftpd.cpp — `ftpd`: the app's FTP server (src/server/ftp_server.cpp) in
// the foreground, sharing a folder until the command is stopped.
#include <thread>

#include "nxsh_cmd.hpp"
#include "platform/platform.hpp"
#include "server/ftp_server.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

int c_ftpd(Cmd& c) {
    Opts o = getopts(c.args, "puP");
    ftp::Options fo;
    fo.port = 2121;
    if (o.vals.count('p')) {
        fo.port = atoi(o.val('p').c_str());
        if (fo.port < 0 || fo.port > 65535 || (o.val('p') != "0" && fo.port == 0)) {
            live_err(c, "ftpd: " + o.val('p') + ": invalid port\n");
            return 2;
        }
    }
    fo.user = o.val('u');
    fo.password = o.val('P');
    if (o.ops.size() > 1) {
        live_err(c, "usage: ftpd [-p PORT] [-u USER] [-P PASSWORD] [DIRECTORY]\n");
        return 2;
    }
    fo.root = c.path(o.ops.empty() ? "/" : o.ops[0]);
    if (!vfs::is_dir(fo.root)) {
        live_err(c, "ftpd: " + (o.ops.empty() ? std::string("/") : o.ops[0]) + ": No such directory\n");
        return 1;
    }
    ftp::Server srv;
    std::string err;
    if (!srv.start(fo, &err)) {
        live_err(c, "ftpd: " + err + "\n");
        return 1;
    }
    std::string& out = live_out(c);
    out += "Serving FTP on 0.0.0.0 port " + std::to_string(srv.port()) + " (" + vfs::display(fo.root) + ", " +
           (fo.password.empty() ? std::string("no password") : "password required") + ") ...\n";
    std::string ip = platform::local_ip();
    if (!ip.empty()) out += "On this network: ftp://" + ip + ":" + std::to_string(srv.port()) + "/\n";
    live_out(c);
    while (c.alive()) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    srv.stop();
    return 0;
}

}  // namespace oc::nxsh
