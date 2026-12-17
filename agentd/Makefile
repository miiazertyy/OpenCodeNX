#---------------------------------------------------------------------------------
# OpenCodeNX's chat agent for the console (OpenCodeNX-chat.nsp): the engine
# and the WebUI's server with no screen, which the OpenCodeNX sysmodule
# starts while the app is closed. Its sources are listed in sources.txt
# (CMake's opencodenx-agentd reads the same list); it is built with
# OCNX_AGENTD, for size, and the app carries it in its romfs.
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

# This folder, from the Makefile's own path (before any include): TOPDIR may
# come from the app's Makefile, which builds this one from its romfs step.
HERE := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
TOPDIR ?= $(CURDIR)
include $(DEVKITPRO)/libnx/switch_rules

TARGET      := OpenCodeNX-chat
BUILD       := build
DATA        := build_data
APP_VERSION ?= 0.0.0-dev
SRC         := $(HERE)/../src
LIST        := $(shell grep "^src/" $(HERE)/sources.txt)

ARCH     := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
OPT      := -Os -ffunction-sections -fdata-sections -flto=auto
# Headers only from these: what uses their code stays in the app.
CFLAGS   := -g -Wall $(OPT) $(ARCH) -I$(SRC) -I$(SRC)/core -I$(SRC)/third_party/mbedtls/include \
            -I$(SRC)/third_party/libgit2/include -I$(SRC)/third_party/libssh2/include \
            -I$(SRC)/third_party/nghttp2/includes -I$(SRC)/third_party/brotli/c/include \
            -DMBEDTLS_USER_CONFIG_FILE=\"mbedtls_oc_user_config.h\" -DNGHTTP2_STATICLIB \
            $(shell $(PORTLIBS)/bin/aarch64-none-elf-pkg-config --cflags libcurl)
CFLAGS   += $(INCLUDE) -D__SWITCH__ -DOC_SWITCH=1 -DOCNX_AGENTD=1 -DAPP_VERSION=\"$(APP_VERSION)\"
CXXFLAGS := $(CFLAGS) -std=gnu++20 -fexceptions -frtti -Wno-psabi
ASFLAGS  := -g $(ARCH)
awk_%.o: CFLAGS += -Wno-char-subscripts
libregexp.o libunicode.o cutils.o: CFLAGS += -w -DNDEBUG -D_GNU_SOURCE -DCONFIG_VERSION=\"2026-06-04\"
LDFLAGS   = -specs=$(DEVKITPRO)/libnx/switch.specs -g $(OPT) $(ARCH) -Wl,--gc-sections -Wl,-Map,$(notdir $*.map)

LIBS     := $(shell $(PORTLIBS)/bin/aarch64-none-elf-pkg-config --libs libcurl) -lz -lnx
LIBDIRS  := $(PORTLIBS) $(LIBNX)

#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))
#---------------------------------------------------------------------------------

export OUTPUT   := $(CURDIR)/$(TARGET)
export TOPDIR   := $(CURDIR)
export VPATH    := $(CURDIR)/source $(sort $(dir $(addprefix $(CURDIR)/../,$(LIST)))) $(SRC)/switch \
                   $(SRC)/third_party/awk $(CURDIR)/$(DATA)
export DEPSDIR  := $(CURDIR)/$(BUILD)

CPPFILES  := main.cpp platform_switch.cpp webui_switch.cpp $(notdir $(filter %.cpp,$(LIST)))
CFILES    := $(notdir $(filter %.c,$(LIST))) $(notdir $(wildcard $(SRC)/third_party/awk/*.c))
BINFILES  := webui.bin

export LD := $(CXX)
export OFILES_BIN  := $(addsuffix .o,$(BINFILES))
export OFILES_SRC  := $(CPPFILES:.cpp=.o) $(CFILES:.c=.o)
export OFILES      := $(OFILES_BIN) $(OFILES_SRC)
export HFILES_BIN  := $(addsuffix .h,$(subst .,_,$(BINFILES)))
export INCLUDE  := $(foreach dir,$(LIBDIRS),-I$(dir)/include) -I$(CURDIR)/$(BUILD)
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)
export APP_JSON := $(TOPDIR)/$(TARGET).json

.PHONY: $(BUILD) clean all

all: $(BUILD)

# The WebUI, gzipped, as the app serves it.
$(DATA)/webui.bin: ../data/webui.html
	@mkdir -p $(DATA)
	@gzip -9 -n -c $< > $@

$(BUILD): $(DATA)/webui.bin
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(DATA) $(TARGET).nsp $(TARGET).nso $(TARGET).npdm $(TARGET).elf

#---------------------------------------------------------------------------------
else
.PHONY: all

DEPENDS := $(OFILES:.o=.d)

all: $(OUTPUT).nsp

$(OUTPUT).nsp: $(OUTPUT).nso $(OUTPUT).npdm
$(OUTPUT).nso: $(OUTPUT).elf
$(OUTPUT).elf: $(OFILES)

$(OFILES_SRC): $(HFILES_BIN)

%.bin.o %_bin.h: %.bin
	@echo $(notdir $<)
	@$(bin2o)

-include $(DEPENDS)

#---------------------------------------------------------------------------------
endif
#---------------------------------------------------------------------------------
