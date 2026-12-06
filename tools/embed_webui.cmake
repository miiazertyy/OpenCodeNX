# Turns data/webui.html into a C++ source for the host build (served as-is).
# The Switch build gzips it and links it with devkitPro's bin2o instead
# (see src/switch/webui_switch.cpp).
file(READ "${IN}" HEX HEX)
string(LENGTH "${HEX}" HEXLEN)
math(EXPR SIZE "${HEXLEN} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," BYTES "${HEX}")
file(WRITE "${OUT}" "// Generated from data/webui.html. Do not edit.\n#include <cstddef>\nnamespace oc::webui {\nstatic const unsigned char kBytes[] = {${BYTES} 0};\nconst unsigned char* data() { return kBytes; }\nsize_t size() { return ${SIZE}; }\nbool gzipped() { return false; }\n}\n")
