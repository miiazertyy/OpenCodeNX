# Turns data/webui.html into a C++ source for the host build (served as-is).
# The Switch build gzips it and links it with devkitPro's bin2o instead.
file(READ "${IN}" HEX HEX)
string(LENGTH "${HEX}" HEXLEN)
math(EXPR SIZE "${HEXLEN} / 2")
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," BYTES "${HEX}")
file(WRITE "${OUT}" "// Generated from data/webui.html. Do not edit.\n#include <cstddef>\nnamespace oc::webui {\nextern const unsigned char kData[] = {${BYTES} 0};\nextern const size_t kSize = ${SIZE};\nextern const bool kGzipped = false;\n}\n")
