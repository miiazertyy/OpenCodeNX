# Host build (Linux/macOS): the portable core, the `opencodenx` CLI, the
# desktop preview of the Switch UI and the unit tests. The Switch NRO itself is
# built with the devkitPro Makefile next to this file.
cmake_minimum_required(VERSION 3.16)
project(OpenCodeNX C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(CURL REQUIRED)
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)

if(NOT DEFINED APP_VERSION)
  set(APP_VERSION "0.0.0-dev")
endif()

file(GLOB CORE_SOURCES CONFIGURE_DEPENDS
  src/core/*.cpp
  src/core/*.c
  src/core/tools/*.cpp
  src/server/*.cpp
  sysmodule/source/ctl_*.cpp
  sysmodule/source/backend_fake.cpp
  overlay/source/ovl_app.cpp
  overlay/source/ovl_ui.cpp
  overlay/source/ovl_kb.cpp
  overlay/source/ovl_draw.cpp
  overlay/source/ovl_net.cpp
  overlay/source/ovl_disk.cpp
  overlay/source/ovl_qr.cpp
  src/ui/qrcodegen.cpp            # for the tests: the overlay's QR codes are checked against it
  devinstaller/source/devinstaller.cpp
  devinstaller/source/screen.cpp
  devinstaller/source/token_page.cpp
)

# The One True AWK, run inside the app (src/third_party/awk/nxawk.h).
file(GLOB AWK_SOURCES CONFIGURE_DEPENDS src/third_party/awk/*.c)
set_source_files_properties(${AWK_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wno-unused-parameter;-Wno-sign-compare")

# Lua 5.4, run inside the app (src/third_party/lua/nxlua.h).
file(GLOB LUA_SOURCES CONFIGURE_DEPENDS src/third_party/lua/*.c)

# QuickJS, for node and qjs (src/core/nxsh_js.cpp). NDEBUG: a value left
# referenced must not abort() the app when the runtime is freed.
file(GLOB QJS_SOURCES CONFIGURE_DEPENDS src/third_party/quickjs/*.c)
set_source_files_properties(${QJS_SOURCES} PROPERTIES
  COMPILE_OPTIONS "-w"
  COMPILE_DEFINITIONS "NDEBUG;_GNU_SOURCE;CONFIG_VERSION=\"2026-06-04\"")

# nghttp2, for node's http2 (src/core/nxsh_http2.cpp), as Node builds it.
file(GLOB NGHTTP2_SOURCES CONFIGURE_DEPENDS src/third_party/nghttp2/*.c)
set_source_files_properties(${NGHTTP2_SOURCES} PROPERTIES
  COMPILE_OPTIONS "-w"
  COMPILE_DEFINITIONS "BUILDING_NGHTTP2;NGHTTP2_STATICLIB;HAVE_CONFIG_H;_U_=")

# Mbed TLS, for node's tls on both sides (src/core/nxsh_tls.cpp), with the
# app's configuration (src/third_party/mbedtls/include/mbedtls_oc_user_config.h).
file(GLOB MBEDTLS_SOURCES CONFIGURE_DEPENDS src/third_party/mbedtls/library/*.c)
set_source_files_properties(${MBEDTLS_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")

# libssh2, for ssh, scp and sftp (src/core/nxsh_ssh.cpp), on this Mbed TLS,
# with TweetNaCl for Ed25519 (src/third_party/libssh2/src/mbedtls_oc.c).
file(GLOB LIBSSH2_SOURCES CONFIGURE_DEPENDS src/third_party/libssh2/src/*.c)
set_source_files_properties(${LIBSSH2_SOURCES} PROPERTIES COMPILE_OPTIONS "-w" COMPILE_DEFINITIONS "HAVE_CONFIG_H")
set(TWEETNACL_SOURCES src/third_party/tweetnacl/tweetnacl.c)
set_source_files_properties(${TWEETNACL_SOURCES} PROPERTIES COMPILE_OPTIONS "-w" COMPILE_DEFINITIONS "randombytes=oc_nacl_randombytes")

# libgit2, for git (src/core/nxsh_git.cpp), on this Mbed TLS and libssh2,
# with llhttp. Built on its own so its headers (config.h, util.h ...) stay
# its own; its objects go into occore.
set(LIBGIT2_DIR src/third_party/libgit2)
file(GLOB LIBGIT2_SOURCES CONFIGURE_DEPENDS
  ${LIBGIT2_DIR}/src/libgit2/*.c ${LIBGIT2_DIR}/src/libgit2/streams/*.c ${LIBGIT2_DIR}/src/libgit2/transports/*.c
  ${LIBGIT2_DIR}/src/util/*.c ${LIBGIT2_DIR}/src/util/unix/*.c ${LIBGIT2_DIR}/src/util/allocators/*.c
  ${LIBGIT2_DIR}/src/util/hash/*.c ${LIBGIT2_DIR}/src/util/hash/sha1dc/*.c
  ${LIBGIT2_DIR}/deps/xdiff/*.c ${LIBGIT2_DIR}/deps/llhttp/*.c)
add_library(git2 OBJECT ${LIBGIT2_SOURCES})
target_include_directories(git2 PRIVATE ${LIBGIT2_DIR}/include ${LIBGIT2_DIR}/src/libgit2 ${LIBGIT2_DIR}/src/util
  ${LIBGIT2_DIR}/deps/xdiff ${LIBGIT2_DIR}/deps/llhttp src/third_party/mbedtls/include src/third_party/libssh2/include)
target_compile_definitions(git2 PRIVATE _GNU_SOURCE SHA1DC_NO_STANDARD_INCLUDES=1
  SHA1DC_CUSTOM_INCLUDE_SHA1_C="git2_util.h" SHA1DC_CUSTOM_INCLUDE_UBC_CHECK_C="git2_util.h"
  "MBEDTLS_USER_CONFIG_FILE=\"mbedtls_oc_user_config.h\"")
target_compile_options(git2 PRIVATE -w)

# Brotli, for node's zlib (src/core/nxsh_js.cpp), its static tables made at
# first use (src/third_party/brotli/README.md).
set(BROTLI_DIR src/third_party/brotli/c)
file(GLOB BROTLI_SOURCES CONFIGURE_DEPENDS ${BROTLI_DIR}/common/*.c ${BROTLI_DIR}/dec/*.c ${BROTLI_DIR}/enc/*.c)
add_library(brotli OBJECT ${BROTLI_SOURCES})
target_include_directories(brotli PRIVATE ${BROTLI_DIR}/include)
target_compile_definitions(brotli PRIVATE BROTLI_EXTERNAL_DICTIONARY_DATA OC_BROTLI_RUNTIME_TABLES)
target_compile_options(brotli PRIVATE -w)

# wasm3, node's WebAssembly and python3's WASI (src/core/nxsh_wasm.cpp, nxsh_wasi.cpp,
# src/third_party/wasm3/README.md).
set(WASM3_DIR src/third_party/wasm3/source)
file(GLOB WASM3_SOURCES CONFIGURE_DEPENDS ${WASM3_DIR}/*.c)
add_library(wasm3 OBJECT ${WASM3_SOURCES})
target_compile_options(wasm3 PRIVATE -w)

# TinyCC, nxsh's tcc (src/core/nxsh_tcc.cpp, src/third_party/tinycc/README.md):
# one compile unit, plus x86-64's va_arg helper for the programs it builds.
add_library(tinycc OBJECT src/third_party/tinycc/libtcc.c src/third_party/tinycc/lib/va_list.c)
target_compile_options(tinycc PRIVATE -w)

add_library(occore STATIC ${CORE_SOURCES} ${AWK_SOURCES} ${LUA_SOURCES} ${QJS_SOURCES} ${NGHTTP2_SOURCES} ${MBEDTLS_SOURCES} ${LIBSSH2_SOURCES} ${TWEETNACL_SOURCES} $<TARGET_OBJECTS:git2> $<TARGET_OBJECTS:brotli> $<TARGET_OBJECTS:wasm3> $<TARGET_OBJECTS:tinycc> src/platform/platform_host.cpp)
target_include_directories(occore PUBLIC src src/core src/third_party/nghttp2/includes src/third_party/mbedtls/include src/third_party/libssh2/include ${LIBGIT2_DIR}/include ${BROTLI_DIR}/include)
target_compile_definitions(occore PUBLIC NGHTTP2_STATICLIB "MBEDTLS_USER_CONFIG_FILE=\"mbedtls_oc_user_config.h\"")
target_compile_definitions(occore PUBLIC APP_VERSION="${APP_VERSION}" OC_HOST=1)
target_compile_definitions(occore PRIVATE OC_ROMFS_DIR="${CMAKE_SOURCE_DIR}/romfs")
target_include_directories(occore PRIVATE ${WASM3_DIR})
target_compile_options(occore PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(occore PUBLIC CURL::libcurl ZLIB::ZLIB Threads::Threads)

# bzip2, xz and zstd for the shell's compressors and tar, when installed
# (libbz2-dev liblzma-dev libzstd-dev); the Switch build always has them.
foreach(lib bz2 lzma zstd)
  string(TOUPPER ${lib} LIBU)
  find_library(${LIBU}_LIBRARY NAMES ${lib})
  if(lib STREQUAL "bz2")
    find_path(${LIBU}_INCLUDE bzlib.h)
  else()
    find_path(${LIBU}_INCLUDE ${lib}.h)
  endif()
  if(${LIBU}_LIBRARY AND ${LIBU}_INCLUDE)
    target_link_libraries(occore PUBLIC ${${LIBU}_LIBRARY})
    target_compile_definitions(occore PUBLIC OC_HAVE_${LIBU}=1)
  else()
    message(STATUS "${lib} not found: the shell's ${lib} support is left out")
  endif()
endforeach()

# Embed the WebUI into the host build as well.
set(WEBUI_SRC ${CMAKE_SOURCE_DIR}/data/webui.html)
set(WEBUI_GEN ${CMAKE_BINARY_DIR}/generated/webui_data.cpp)
add_custom_command(
  OUTPUT ${WEBUI_GEN}
  COMMAND ${CMAKE_COMMAND} -DIN=${WEBUI_SRC} -DOUT=${WEBUI_GEN} -P ${CMAKE_SOURCE_DIR}/tools/embed_webui.cmake
  DEPENDS ${WEBUI_SRC} ${CMAKE_SOURCE_DIR}/tools/embed_webui.cmake
)
target_sources(occore PRIVATE ${WEBUI_GEN})

add_executable(opencodenx src/host/main.cpp)
target_link_libraries(opencodenx PRIVATE occore)

# The headless agent (chat while the app is closed), from its own short list
# of sources: it must link without the shell's heavy parts.
file(STRINGS agentd/sources.txt AGENTD_LIST REGEX "^src/")
add_executable(opencodenx-agentd src/host/agentd_main.cpp src/platform/platform_host.cpp ${AGENTD_LIST} ${AWK_SOURCES} ${WEBUI_GEN})
target_compile_definitions(opencodenx-agentd PRIVATE OCNX_AGENTD=1 NGHTTP2_STATICLIB "MBEDTLS_USER_CONFIG_FILE=\"mbedtls_oc_user_config.h\""
  APP_VERSION="${APP_VERSION}" OC_HOST=1 OC_ROMFS_DIR="${CMAKE_SOURCE_DIR}/romfs")
target_include_directories(opencodenx-agentd PRIVATE $<TARGET_PROPERTY:occore,INCLUDE_DIRECTORIES>)
target_compile_options(opencodenx-agentd PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(opencodenx-agentd PRIVATE CURL::libcurl ZLIB::ZLIB Threads::Threads)

add_executable(oc_tests tests/test_main.cpp)
target_link_libraries(oc_tests PRIVATE occore)
target_compile_definitions(oc_tests PRIVATE OC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
enable_testing()
add_test(NAME core COMMAND oc_tests)

# Desktop preview of the Switch interface (SDL2), for screenshots and testing.
find_package(PkgConfig)
if(PkgConfig_FOUND)
  pkg_check_modules(SDL2 IMPORTED_TARGET sdl2 SDL2_ttf)
endif()
file(GLOB UI_SOURCES CONFIGURE_DEPENDS src/ui/*.cpp)
list(REMOVE_ITEM UI_SOURCES ${CMAKE_SOURCE_DIR}/src/ui/qrcodegen.cpp)   # in occore: the overlay's QR codes are checked against it
if(SDL2_FOUND AND UI_SOURCES)
  add_executable(opencodenx-ui ${UI_SOURCES})
  target_link_libraries(opencodenx-ui PRIVATE occore PkgConfig::SDL2)
endif()
