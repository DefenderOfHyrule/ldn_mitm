ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

DEVKITA64 ?= $(DEVKITPRO)/devkitA64
LIBNX     ?= $(DEVKITPRO)/libnx

PREFIX    ?= $(DEVKITA64)/bin/aarch64-none-elf-
CROSS     := $(PREFIX)
CC        := $(CROSS)gcc
CXX       := $(CROSS)g++
LD        := $(CXX)

TARGET    := ldn_mitm
BUILD     := build
SOURCES   := src
APP_JSON  := res/app.json

TOOLS     := $(DEVKITPRO)/tools/bin
NPDMTOOL  := $(TOOLS)/npdmtool
ELF2NSO   := $(TOOLS)/elf2nso
BUILD_PFS0:= $(TOOLS)/build_pfs0

ARCH      := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE

LDN_MITM_VERSION ?= dev
TARGET_VERSION := $(LDN_MITM_VERSION)
VERSION_DEFINES := -DGITDESCVER=\"$(TARGET_VERSION)-libnx\"

LWIP      := deps/lwip/src
INCLUDES  := -Isrc -Isrc/net -I$(LWIP)/include -I$(LIBNX)/include

CFLAGS    := -g -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers \
             -ffunction-sections -fdata-sections $(ARCH) $(INCLUDES) $(VERSION_DEFINES) -D__SWITCH__ -D_GNU_SOURCE
CXXFLAGS  := $(CFLAGS) -std=gnu++17 -fno-rtti -fno-exceptions
LDFLAGS   := -specs=$(LIBNX)/switch.specs -L$(LIBNX)/lib -g $(ARCH) -Wl,--gc-sections -Wl,-Map,$(BUILD)/$(TARGET).map
LIBS      := -lnx

CPPFILES  := $(wildcard $(SOURCES)/*.cpp)
CFILES    := $(wildcard $(SOURCES)/*.c)
NETFILES  := $(wildcard $(SOURCES)/net/*.cpp)
LWIPFILES := $(wildcard $(LWIP)/core/*.c) $(wildcard $(LWIP)/core/ipv4/*.c) $(wildcard $(LWIP)/api/*.c)
OFILES    := $(patsubst $(SOURCES)/%.cpp,$(BUILD)/%.o,$(CPPFILES)) \
             $(patsubst $(SOURCES)/%.c,$(BUILD)/%.o,$(CFILES)) \
             $(patsubst $(SOURCES)/net/%.cpp,$(BUILD)/net/%.o,$(NETFILES)) \
             $(patsubst %.c,$(BUILD)/lwip/%.o,$(notdir $(LWIPFILES)))

LWIP_CFLAGS := -g -O2 -ffunction-sections -fdata-sections $(ARCH) $(INCLUDES) -D__SWITCH__ -D_GNU_SOURCE -std=gnu11 -w
vpath %.c $(LWIP)/core $(LWIP)/core/ipv4 $(LWIP)/api

.PHONY: all nsp elf clean

all: $(BUILD)/$(TARGET).nsp

$(BUILD)/ldn_services.o: $(BUILD)/version.stamp

$(BUILD)/version.stamp: FORCE | $(BUILD)
	@echo '$(TARGET_VERSION)' | cmp -s - $@ || echo '$(TARGET_VERSION)' > $@

FORCE:

nsp: $(BUILD)/$(TARGET).nsp
elf: $(BUILD)/$(TARGET).elf

$(BUILD)/$(TARGET).npdm: $(APP_JSON) | $(BUILD)
	@echo "  NPDM $@"
	@$(NPDMTOOL) $< $@

$(BUILD)/$(TARGET).nso: $(BUILD)/$(TARGET).elf
	@echo "  NSO  $@"
	@$(ELF2NSO) $< $@

$(BUILD)/$(TARGET).nsp: $(BUILD)/$(TARGET).nso $(BUILD)/$(TARGET).npdm
	@echo "  NSP  $@"
	@rm -rf $(BUILD)/exefs && mkdir -p $(BUILD)/exefs
	@cp $(BUILD)/$(TARGET).npdm $(BUILD)/exefs/main.npdm
	@cp $(BUILD)/$(TARGET).nso $(BUILD)/exefs/main
	@$(BUILD_PFS0) $(BUILD)/exefs $@

$(BUILD):
	@mkdir -p $@

$(BUILD)/%.o: $(SOURCES)/%.cpp | $(BUILD)
	@echo "  CXX  $<"
	@$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/%.o: $(SOURCES)/%.c | $(BUILD)
	@echo "  CC   $<"
	@$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/net/%.o: $(SOURCES)/net/%.cpp | $(BUILD)
	@mkdir -p $(BUILD)/net
	@echo "  CXX  $<"
	@$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/lwip/%.o: %.c | $(BUILD)
	@mkdir -p $(BUILD)/lwip
	@echo "  CC   $<"
	@$(CC) $(LWIP_CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/$(TARGET).elf: $(OFILES)
	@echo "  LD   $@"
	@$(LD) $(LDFLAGS) -o $@ $(OFILES) $(LIBS)

-include $(OFILES:.o=.d)

clean:
	@rm -rf $(BUILD)
