#---------------------------------------------------------------------------------
# OpenCodeNX — Nintendo Switch homebrew (NRO) build, devkitPro / libnx.
#
#   make            build OpenCodeNX.nro
#   make clean
#
# Needs devkitA64, libnx and the portlibs: switch-sdl2 switch-sdl2_ttf
# switch-curl switch-zlib switch-bzip2 switch-liblzma switch-zstd
# (dkp-pacman -S switch-dev switch-sdl2 switch-sdl2_ttf switch-curl switch-bzip2 switch-liblzma switch-zstd).
# The host build (CLI, tests, desktop preview of the UI) uses CMake instead.
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITPRO)/libnx/switch_rules

#---------------------------------------------------------------------------------
TARGET      := OpenCodeNX
BUILD       := build_switch
SOURCES     := src/core src/core/tools src/server src/ui src/switch src/third_party/awk src/third_party/lua src/third_party/quickjs src/third_party/nghttp2 src/third_party/mbedtls/library src/third_party/tweetnacl
DATA        := build_switch_data
INCLUDES    := src src/core src/third_party/nghttp2/includes src/third_party/libssh2/include src/third_party/libgit2/include
ROMFS       := romfs

APP_TITLE   := OpenCodeNX
APP_AUTHOR  := miiazertyy
# The release workflow passes the tag's version (make APP_VERSION=0.2.0); any
# other build is a development build, which every release replaces.
APP_VERSION ?= 0.0.0-dev
ICON        := icon.jpg

#---------------------------------------------------------------------------------
ARCH     := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE

# Each function and variable in its own section, so the linker drops what
# nothing uses (--gc-sections), and link-time optimisation across files.
OPT      := -O2 -ffunction-sections -fdata-sections -flto=auto

# Our Mbed TLS, libssh2 and Brotli headers come before the portlibs' (which
# have an older Mbed TLS and libssh2 1.10).
CFLAGS   := -g -Wall $(OPT) $(ARCH) $(DEFINES) -I$(TOPDIR)/src/third_party/mbedtls/include \
            -I$(TOPDIR)/src/third_party/libssh2/include -I$(TOPDIR)/src/third_party/brotli/c/include \
            -I$(TOPDIR)/src/third_party/zstd \
            -DMBEDTLS_USER_CONFIG_FILE=\"mbedtls_oc_user_config.h\" \
            $(shell $(PORTLIBS)/bin/aarch64-none-elf-pkg-config --cflags sdl2 SDL2_ttf libcurl)
CFLAGS   += $(INCLUDE) -DNGHTTP2_STATICLIB -D__SWITCH__ -DOC_SWITCH=1 -DOC_HAVE_BZ2=1 -DOC_HAVE_LZMA=1 -DOC_HAVE_ZSTD=1 -DAPP_VERSION=\"$(APP_VERSION)\"
CXXFLAGS := $(CFLAGS) -std=gnu++20 -fexceptions -frtti -Wno-psabi
ASFLAGS  := -g $(ARCH)
# The One True AWK, as written (src/third_party/awk).
awk_%.o: CFLAGS += -Wno-char-subscripts
# QuickJS (src/third_party/quickjs). NDEBUG: a value left referenced must not
# abort() the app when the runtime is freed.
QJS_FLAGS := -w -DNDEBUG -D_GNU_SOURCE -DCONFIG_VERSION=\"2026-06-04\"
quickjs.o libregexp.o libunicode.o cutils.o dtoa.o: CFLAGS += $(QJS_FLAGS)
# nghttp2 (src/third_party/nghttp2), for node's http2, as Node builds it.
nghttp2_%.o sfparse.o: CFLAGS += -w -DBUILDING_NGHTTP2 -DHAVE_CONFIG_H -D_U_=
# Mbed TLS (src/third_party/mbedtls), for node's tls, as it is written.
MBEDTLS_OBJS := $(patsubst %.c,%.o,$(notdir $(wildcard $(TOPDIR)/src/third_party/mbedtls/library/*.c)))
$(MBEDTLS_OBJS): CFLAGS += -w
# TweetNaCl (src/third_party/tweetnacl), libssh2's Ed25519, with Mbed TLS's
# randomness (src/third_party/libssh2/src/mbedtls_oc.c).
tweetnacl.o: CFLAGS += -w -Drandombytes=oc_nacl_randombytes
# libssh2 (src/third_party/libssh2), for ssh, scp and sftp, on this Mbed TLS.
# Its objects get an ssh2_ prefix: five of its files have the name of one of
# the app's (agent, session) or Mbed TLS's (pem, poly1305, version).
LIBSSH2_DIR := src/third_party/libssh2/src
ssh2_%.o: $(TOPDIR)/$(LIBSSH2_DIR)/%.c
	$(SILENTMSG) $(notdir $<)
	$(SILENTCMD)$(CC) -MMD -MP -MF $(DEPSDIR)/ssh2_$*.d $(CFLAGS) -w -DHAVE_CONFIG_H -c $< -o $@ $(ERROR_FILTER)
# libgit2 (src/third_party/libgit2), for git, on this Mbed TLS and libssh2,
# with llhttp. Each of its folders gets a prefix of its own (their files share
# names with each other's and the app's), and its folders come first for its
# own quote includes (it has a config.h, as nghttp2 does).
LIBGIT2   := src/third_party/libgit2
GIT2_DIRS := git2:src/libgit2 git2s:src/libgit2/streams git2t:src/libgit2/transports \
             git2u:src/util git2x:src/util/unix git2a:src/util/allocators \
             git2h:src/util/hash git2d:src/util/hash/sha1dc xdiff:deps/xdiff llhttp:deps/llhttp
GIT2_FLAGS = -w -Os $(foreach d,src/libgit2 src/util,-iquote $(TOPDIR)/$(LIBGIT2)/$(d)) \
             $(foreach d,deps/xdiff deps/llhttp,-I$(TOPDIR)/$(LIBGIT2)/$(d)) \
             -I$(TOPDIR)/$(LIBGIT2)/include -D_GNU_SOURCE -DSHA1DC_NO_STANDARD_INCLUDES=1 \
             -DSHA1DC_CUSTOM_INCLUDE_SHA1_C=\"git2_util.h\" -DSHA1DC_CUSTOM_INCLUDE_UBC_CHECK_C=\"git2_util.h\"
define GIT2_RULE
$(1)_%.o: $$(TOPDIR)/$$(LIBGIT2)/$(2)/%.c
	$$(SILENTMSG) $$(notdir $$<)
	$$(SILENTCMD)$$(CC) -MMD -MP -MF $$(DEPSDIR)/$(1)_$$*.d $$(CFLAGS) $$(GIT2_FLAGS) -c $$< -o $$@ $$(ERROR_FILTER)
endef
git2_split = $(word $(2),$(subst :, ,$(1)))
$(foreach e,$(GIT2_DIRS),$(eval $(call GIT2_RULE,$(call git2_split,$(e),1),$(call git2_split,$(e),2))))
GIT2_OBJS = $(foreach e,$(GIT2_DIRS),$(addprefix $(call git2_split,$(e),1)_,$(notdir $(patsubst %.c,%.o,$(wildcard $(LIBGIT2)/$(call git2_split,$(e),2)/*.c)))))
# Brotli (src/third_party/brotli), for node's zlib, with its static tables
# made at first use. Its folders get a prefix each (platform.c is also Mbed
# TLS's).
BROTLI    := src/third_party/brotli/c
BR_DIRS   := brc:common brd:dec bre:enc
define BR_RULE
$(1)_%.o: $$(TOPDIR)/$$(BROTLI)/$(2)/%.c
	$$(SILENTMSG) $$(notdir $$<)
	$$(SILENTCMD)$$(CC) -MMD -MP -MF $$(DEPSDIR)/$(1)_$$*.d $$(CFLAGS) -w -Os -DBROTLI_EXTERNAL_DICTIONARY_DATA -DOC_BROTLI_RUNTIME_TABLES -c $$< -o $$@ $$(ERROR_FILTER)
endef
$(foreach e,$(BR_DIRS),$(eval $(call BR_RULE,$(call git2_split,$(e),1),$(call git2_split,$(e),2))))
BR_OBJS = $(foreach e,$(BR_DIRS),$(addprefix $(call git2_split,$(e),1)_,$(notdir $(patsubst %.c,%.o,$(wildcard $(BROTLI)/$(call git2_split,$(e),2)/*.c)))))
# Zstandard (src/third_party/zstd), for zstd, tar and node's zlib, built for
# size without the legacy formats or threads (devkitPro's libzstd is built
# for speed: 527 KB). The same bytes either way.
ZSTD      := src/third_party/zstd
ZS_DIRS   := zsc:common zsx:compress zsd:decompress
ZS_FLAGS  := -w -Os -DZSTD_LEGACY_SUPPORT=0 -DZSTD_NO_INLINE -DZSTD_DISABLE_ASM -DZSTD_TRACE=0 \
             -DHUF_FORCE_DECOMPRESS_X1 -DZSTD_FORCE_DECOMPRESS_SEQUENCES_SHORT
define ZS_RULE
$(1)_%.o: $$(TOPDIR)/$$(ZSTD)/$(2)/%.c
	$$(SILENTMSG) $$(notdir $$<)
	$$(SILENTCMD)$$(CC) -MMD -MP -MF $$(DEPSDIR)/$(1)_$$*.d $$(CFLAGS) $$(ZS_FLAGS) -c $$< -o $$@ $$(ERROR_FILTER)
endef
$(foreach e,$(ZS_DIRS),$(eval $(call ZS_RULE,$(call git2_split,$(e),1),$(call git2_split,$(e),2))))
ZS_OBJS = $(foreach e,$(ZS_DIRS),$(addprefix $(call git2_split,$(e),1)_,$(notdir $(patsubst %.c,%.o,$(wildcard $(ZSTD)/$(call git2_split,$(e),2)/*.c)))))
# wasm3 (src/third_party/wasm3), node's WebAssembly. Its objects get a w3_
# prefix; nxsh_wasm.cpp (node's WebAssembly) and nxsh_wasi.cpp (WASI, for
# python3) use its headers.
WASM3     := src/third_party/wasm3/source
w3_%.o: $(TOPDIR)/$(WASM3)/%.c
	$(SILENTMSG) $(notdir $<)
	$(SILENTCMD)$(CC) -MMD -MP -MF $(DEPSDIR)/w3_$*.d $(CFLAGS) -w -Os -c $< -o $@ $(ERROR_FILTER)
nxsh_wasm.o nxsh_wasi.o: CXXFLAGS += -I$(TOPDIR)/$(WASM3)
W3_OBJS = $(addprefix w3_,$(notdir $(patsubst %.c,%.o,$(wildcard $(WASM3)/*.c))))
# TinyCC (src/third_party/tinycc), nxsh's tcc: one compile unit (libtcc.c
# includes the rest of the compiler, the AArch64 back end and the command
# line, ocnx_driver.c), built for size. A pattern rule, as an explicit one
# here would become make's default goal.
TINYCC    := src/third_party/tinycc
tcc_%.o: $(TOPDIR)/$(TINYCC)/%.c
	$(SILENTMSG) $(notdir $<)
	$(SILENTCMD)$(CC) -MMD -MP -MF $(DEPSDIR)/tcc_$*.d $(CFLAGS) -w -Os -c $< -o $@ $(ERROR_FILTER)
# Built for size: what isn't on the UI's or the agent's hot path. That is the
# shell and its commands (git included), the tools, the WebUI server, the
# paired PC, sessions, config, the providers' stream parsers (they wait on
# the network), the engine (events and tool calls, between waits on the
# model), the explorer and editor, the QR code, the Switch's platform glue,
# the codec wrappers and the HTTP client (they wait on the user, the SD card
# or the network), Lua, and most of the third-party code. The UI's drawing,
# JSON, QuickJS's engine and Mbed TLS's ciphers, hashes and big numbers
# stay -O2.
SIZE_OBJS := $(patsubst %.cpp,%.o,$(notdir $(wildcard $(TOPDIR)/src/core/nxsh*.cpp))) \
             $(patsubst %.cpp,%.o,$(notdir $(wildcard $(TOPDIR)/src/core/tools/*.cpp))) \
             server.o api_v2.o ftp_server.o mtp.o mtp_usb.o automation.o catalog.o claude_oauth.o codec.o diff.o syntax.o pty.o runner.o mcp.o plugins.o references.o \
             nxsh_tcc_libc.o engine.o engine_tasks.o agent.o session.o vfs.o ecma_regex.o variant.o keyboard.o zip.o updater.o config.o permission.o ttf.o miniapp.o miniapp_lua.o miniapp_js.o nro.o jpeg_decode.o \
             app_files.o app_menus.o app_side.o app_session.o qrcodegen.o places_switch.o platform_switch.o posix_switch.o codec.o http.o \
             llm_anthropic.o llm_openai.o llm_responses.o leaked_calls.o report.o report_app.o \
             runner_client.o console_ctl.o screenshot.o tour.o hekate.o \
             $(patsubst %.c,%.o,$(notdir $(wildcard $(TOPDIR)/src/third_party/lua/*.c))) \
             libregexp.o libunicode.o cutils.o dtoa.o tweetnacl.o sfparse.o \
             $(filter-out aes.o aesce.o gcm.o chacha20.o chachapoly.o poly1305.o sha1.o sha256.o \
               sha512.o bignum.o bignum_core.o ecp.o ecp_curves.o,$(MBEDTLS_OBJS))
$(SIZE_OBJS): CFLAGS += -Os
$(SIZE_OBJS): CXXFLAGS += -Os
awk_%.o nghttp2_%.o ssh2_%.o: CFLAGS += -Os
LDFLAGS   = -specs=$(DEVKITPRO)/libnx/switch.specs -g $(OPT) $(ARCH) -Wl,--gc-sections -Wl,-Map,$(notdir $*.map)

# The graphics driver (Mesa), the fonts' libraries and libpng, without their
# exception tables (.eh_frame, about 640 KB of the NRO): none of them catches
# an exception or calls back into code that throws one. The link finds these
# copies first (-Lslim).
SLIM_LIBS := EGL glapi drm_nouveau harfbuzz freetype png16
SLIM      := $(SLIM_LIBS:%=slim/lib%.a)
LDFLAGS   += -Lslim

LIBS     := $(shell $(PORTLIBS)/bin/aarch64-none-elf-pkg-config --libs sdl2 SDL2_ttf libcurl) -llzma -lbz2 -lz -lnx
LIBDIRS  := $(PORTLIBS) $(LIBNX)

#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#---------------------------------------------------------------------------------

export OUTPUT   := $(CURDIR)/$(TARGET)
export TOPDIR   := $(CURDIR)
export VPATH    := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) $(foreach dir,$(DATA),$(CURDIR)/$(dir))
export DEPSDIR  := $(CURDIR)/$(BUILD)

CFILES    := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
# agentd*.cpp: the chat agent's own (agentd/Makefile builds it).
CPPFILES  := $(filter-out agentd.cpp agentd_stubs.cpp,$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp))))
SFILES    := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
BINFILES  := webui.bin

export LD := $(CXX)

export OFILES_BIN  := $(addsuffix .o,$(BINFILES))
export OFILES_SRC  := $(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o) \
                      $(addprefix ssh2_,$(notdir $(patsubst %.c,%.o,$(wildcard $(LIBSSH2_DIR)/*.c)))) $(GIT2_OBJS) $(BR_OBJS) $(ZS_OBJS) $(W3_OBJS) tcc_libtcc.o
export OFILES      := $(OFILES_BIN) $(OFILES_SRC)
export HFILES_BIN  := $(addsuffix .h,$(subst .,_,$(BINFILES)))

export INCLUDE  := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
                   $(foreach dir,$(LIBDIRS),-I$(dir)/include) \
                   -I$(CURDIR)/$(BUILD)
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)

export APP_ICON := $(TOPDIR)/$(ICON)
export NROFLAGS += --icon=$(APP_ICON) --nacp=$(CURDIR)/$(TARGET).nacp
export NROFLAGS += --romfsdir=$(CURDIR)/$(DATA)/romfs

.PHONY: $(BUILD) clean all webui romfs

all: $(BUILD)

# The Web UI is served gzipped; bin2o turns it into webui_bin / webui_bin_size.
webui: $(DATA)/webui.bin

$(DATA)/webui.bin: data/webui.html
	@mkdir -p $(DATA)
	@gzip -9 -n -c $< > $@

# The romfs as the NRO carries it: Node's library (romfs/js/node, about 4 MB
# of JavaScript), the browser engine (romfs/js/browser), the plugin host (romfs/js/plugin), python3's own modules (romfs/python), tcc's headers
# (romfs/tcc/include), the console's fonts,
# the OpenCodeNX sysmodule (console control, built from sysmodule/ first; the app
# installs it in /atmosphere/contents), the in-game overlay (built from
# overlay/; the app puts it in /switch/.overlays), the built-in model list and
# the menus' languages (romfs/lang.tsv) packed with
# Brotli (about 270 KB smaller than gzip), each unpacked when it is first read
# (zip::read_bundled); gzip where there is no brotli tool. Before that,
# tools/strip_js.py takes the comments and indentation out of the JavaScript
# (every line stays where it was, so errors name the right lines), and
# tools/pack_js.py puts Node's library in a few packs. The WebUI's code
# (romfs/web/*.js) is gzipped, as browsers take that over plain HTTP.
BROTLI := $(shell command -v brotli 2>/dev/null)
PYTHON3 := $(shell command -v python3 2>/dev/null)
ifneq ($(PYTHON3),)
NODE_LIB := $(DATA)/romfs/js/node/pack* $(DATA)/romfs/js/node/index
else
NODE_LIB := $(DATA)/romfs/js/node/*.js
endif
romfs:
	@mkdir -p $(DATA)/romfs
	@rm -f $(DATA)/romfs/js/node/*.js $(DATA)/romfs/js/node/*.js.gz $(DATA)/romfs/js/node/*.js.br \
	       $(DATA)/romfs/js/node/pack* $(DATA)/romfs/js/node/index* \
	       $(DATA)/romfs/js/browser/*.js $(DATA)/romfs/js/browser/*.js.gz $(DATA)/romfs/js/browser/*.js.br \
	       $(DATA)/romfs/js/plugin/*.js $(DATA)/romfs/js/plugin/*.js.gz $(DATA)/romfs/js/plugin/*.js.br \
	       $(DATA)/romfs/python/*.py $(DATA)/romfs/python/*.py.gz $(DATA)/romfs/python/*.py.br \
	       $(DATA)/romfs/web/*.js $(DATA)/romfs/web/*.js.gz $(DATA)/romfs/fonts/*.ttf $(DATA)/romfs/fonts/*.ttf.br \
	       $(DATA)/romfs/models.tsv $(DATA)/romfs/models.tsv.br $(DATA)/romfs/lang.tsv $(DATA)/romfs/lang.tsv.br $(DATA)/romfs/lang.tsv.gz
	@cp -r $(ROMFS)/. $(DATA)/romfs/
	@# The console slants Regular for italics (SDL_ttf): 107 KB of room.
	@rm -f $(DATA)/romfs/fonts/JetBrainsMono-Italic.ttf.gz
	@$(MAKE) --no-print-directory -C sysmodule APP_VERSION=$(APP_VERSION)
	@mkdir -p $(DATA)/romfs/sysmodule
	@$(MAKE) --no-print-directory -C overlay APP_VERSION=$(APP_VERSION)
	@$(MAKE) --no-print-directory -C agentd APP_VERSION=$(APP_VERSION)
	@rm -f $(DATA)/romfs/sysmodule/exefs.nsp.br $(DATA)/romfs/sysmodule/exefs.nsp.gz $(DATA)/romfs/sysmodule/opencodenx.ovl.br $(DATA)/romfs/sysmodule/opencodenx.ovl.gz \
	       $(DATA)/romfs/sysmodule/agentd.nsp $(DATA)/romfs/sysmodule/agentd.nsp.br $(DATA)/romfs/sysmodule/agentd.nsp.gz
	@cp overlay/opencodenx.ovl $(DATA)/romfs/sysmodule/opencodenx.ovl
	@cp sysmodule/toolbox.json $(DATA)/romfs/sysmodule/toolbox.json
ifneq ($(PYTHON3),)
	@$(PYTHON3) tools/nsp_uncompress.py sysmodule/OpenCodeNX.nsp $(DATA)/romfs/sysmodule/exefs.nsp
	@$(PYTHON3) tools/nsp_uncompress.py agentd/OpenCodeNX-chat.nsp $(DATA)/romfs/sysmodule/agentd.nsp
else
	@cp sysmodule/OpenCodeNX.nsp $(DATA)/romfs/sysmodule/exefs.nsp
	@cp agentd/OpenCodeNX-chat.nsp $(DATA)/romfs/sysmodule/agentd.nsp
endif
ifneq ($(PYTHON3),)
	@$(PYTHON3) tools/strip_js.py $(DATA)/romfs/js/node/*.js $(DATA)/romfs/js/browser/*.js $(DATA)/romfs/js/plugin/*.js
	@$(PYTHON3) tools/pack_js.py $(DATA)/romfs/js/node
else
	@echo "python3 not found: the romfs keeps its JavaScript comments (a bigger NRO)"
endif
ifneq ($(BROTLI),)
	@gzip -d -f $(DATA)/romfs/fonts/*.ttf.gz $(DATA)/romfs/models.tsv.gz
	@$(BROTLI) -q 11 -w 22 -f --rm $(NODE_LIB) $(DATA)/romfs/js/browser/*.js $(DATA)/romfs/js/plugin/*.js $(DATA)/romfs/python/*.py $(DATA)/romfs/fonts/*.ttf \
	                              $(DATA)/romfs/models.tsv $(DATA)/romfs/lang.tsv $(DATA)/romfs/sysmodule/exefs.nsp $(DATA)/romfs/sysmodule/opencodenx.ovl \
	                              $(DATA)/romfs/sysmodule/agentd.nsp \
	                              $(DATA)/romfs/tcc/include/*.h $(DATA)/romfs/tcc/include/sys/*.h
else
	@echo "brotli not found: the romfs is packed with gzip (a bigger NRO)"
	@gzip -9 -n -f $(NODE_LIB) $(DATA)/romfs/js/browser/*.js $(DATA)/romfs/js/plugin/*.js $(DATA)/romfs/python/*.py $(DATA)/romfs/lang.tsv $(DATA)/romfs/sysmodule/exefs.nsp \
	              $(DATA)/romfs/sysmodule/agentd.nsp \
	              $(DATA)/romfs/sysmodule/opencodenx.ovl $(DATA)/romfs/tcc/include/*.h $(DATA)/romfs/tcc/include/sys/*.h
endif
	@gzip -9 -n -f $(DATA)/romfs/web/*.js

# CPython for python3 (python-wasi.zip, made by tools/python_wasi.sh; CI
# builds it first) goes after the NRO's assets, where python3 finds it and
# asks to unpack it the first time it is needed (tools/nro_python.py). Without
# the zip, the NRO carries no Python.
PYTHON_WASI ?= python-wasi.zip
all:
ifneq ($(wildcard $(PYTHON_WASI)),)
ifneq ($(PYTHON3),)
	@$(PYTHON3) tools/nro_python.py $(TARGET).nro $(PYTHON_WASI)
else
	@echo "python3 not found: the NRO carries no Python"
endif
else
	@echo "$(PYTHON_WASI) not found: the NRO carries no Python"
endif

$(BUILD): $(DATA)/webui.bin romfs
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(DATA) $(TARGET).nro $(TARGET).nacp $(TARGET).elf
	@$(MAKE) --no-print-directory -C sysmodule clean
	@$(MAKE) --no-print-directory -C agentd clean
	@$(MAKE) --no-print-directory -C overlay clean

#---------------------------------------------------------------------------------
else
.PHONY: all

DEPENDS := $(OFILES:.o=.d)

all: $(OUTPUT).nro

$(OUTPUT).nro: $(OUTPUT).elf $(OUTPUT).nacp
$(OUTPUT).elf: $(OFILES) $(SLIM)

slim/%.a: $(PORTLIBS)/lib/%.a
	@mkdir -p slim
	@$(PREFIX)objcopy -R .eh_frame -R .rela.eh_frame $< $@

$(OFILES_SRC): $(HFILES_BIN)

%.bin.o %_bin.h: %.bin
	@echo $(notdir $<)
	@$(bin2o)

-include $(DEPENDS)

#---------------------------------------------------------------------------------
endif
#---------------------------------------------------------------------------------
