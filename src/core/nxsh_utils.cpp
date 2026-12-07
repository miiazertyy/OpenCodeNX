// nxsh_utils.cpp — more of the usual commands (Phase 6.1b): awk and the
// text, file and system utilities scripts expect.
#include <algorithm>
#include <cstring>
#include <map>
#include <string>

#include "nxsh.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

int c_awk(Cmd& c);   // nxsh_awk.cpp

void util_builtins(std::map<std::string, Builtin>& m) {
    m["awk"] = c_awk;
    m["nawk"] = c_awk;
    m["gawk"] = c_awk;
    m["mawk"] = c_awk;
}

void util_help(std::map<std::string, std::string>& h) {
    h["awk"] = "awk [-F FS] [-v VAR=VAL] [-f FILE | 'PROG'] [FILE...]   the One True AWK";
}

}  // namespace oc::nxsh
