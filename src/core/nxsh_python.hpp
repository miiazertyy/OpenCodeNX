// nxsh_python.hpp — what pip (nxsh_pip.cpp) needs of python3 (nxsh_python.cpp).
#pragma once
#include <string>

#include "nxsh.hpp"

namespace oc::nxsh {

std::string python_home();              // /switch/OpenCodeNX/python
std::string python_version();           // the installed runtime's ("3.15.3"), or ""
std::string python_site_packages();     // python_home()/lib/python3.X/site-packages
// The runtime, installed first when it isn't yet. False (and a message) when
// it can't be.
bool python_ensure_runtime(Cmd& c);

int c_python(Cmd& c);
int c_pip(Cmd& c);

}  // namespace oc::nxsh
