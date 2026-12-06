// webui_switch.cpp — the gzipped WebUI linked into the NRO by bin2o
// (the Makefile gzips data/webui.html into webui.bin).
#include <cstddef>

#include "webui_bin.h"

namespace oc::webui {
const unsigned char* data() { return webui_bin; }
size_t size() { return webui_bin_size; }
bool gzipped() { return true; }
}  // namespace oc::webui
