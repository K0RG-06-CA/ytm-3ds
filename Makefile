#---------------------------------------------------------------------------------
.SUFFIXES:
#---------------------------------------------------------------------------------

ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM in your environment. export DEVKITARM=<path to>devkitARM")
endif

TOPDIR ?= $(CURDIR)
include $(DEVKITARM)/3ds_rules

#---------------------------------------------------------------------------------
# Application Metadata
#---------------------------------------------------------------------------------
TARGET          := ytm-3ds
BUILD           := build
SOURCES         := source source/ui source/audio source/net source/storage
DATA            := data
INCLUDES        := source
GRAPHICS        := gfx
ROMFS           := romfs

APP_TITLE       := YTM-3DS
APP_DESCRIPTION := YouTube Music & Pocket MP3 Player (Win Vista)
APP_AUTHOR      := ytm-3ds
APP_ICON        := $(TOPDIR)/gfx/icon.png

#---------------------------------------------------------------------------------
# Compiler & Linker Flags
#---------------------------------------------------------------------------------
ARCH            := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft

CFLAGS          := -Wall -Wextra -Wformat=2 -Wformat-security -Werror=format-security \
                   -O2 -DNDEBUG -D_GLIBCXX_ASSERTIONS -D_FORTIFY_SOURCE=2 -fstack-protector-strong -mword-relocations \
                   -ffunction-sections -fdata-sections \
                   $(ARCH)

CFLAGS          += $(INCLUDE) -D__3DS__

CXXFLAGS        := $(CFLAGS) -fno-rtti -fno-exceptions -std=gnu++17

ASFLAGS         := $(ARCH)
LDFLAGS         := -specs=3dsx.specs $(ARCH) -Wl,--gc-sections -Wl,-Map,$(notdir $*.map)

LIBS            := -lcitro2d -lcitro3d \
                   -lcurl -lmbedtls -lmbedx509 -lmbedcrypto \
                   -ljansson -lopusfile -lopus -logg -lmpg123 -ljpeg -lz \
                   -lctru -lm

LIBDIRS         := $(CTRULIB) $(PORTLIBS)

#---------------------------------------------------------------------------------
# Build boilerplate
#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT   := $(CURDIR)/$(TARGET)
export TOPDIR   := $(CURDIR)

export VPATH    := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
                   $(foreach dir,$(DATA),$(CURDIR)/$(dir)) \
                   $(foreach dir,$(GRAPHICS),$(CURDIR)/$(dir))

export DEPSDIR  := $(CURDIR)/$(BUILD)

CFILES          := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES        := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES          := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
GFXFILES        := $(foreach dir,$(GRAPHICS),$(notdir $(wildcard $(dir)/*.t3s)))

export LD       := $(CXX)
export OFILES   := $(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export T3XFILES := $(GFXFILES:.t3s=.t3x)
export INCLUDE  := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
                   $(foreach dir,$(LIBDIRS),-I$(dir)/include) \
                   -I$(PORTLIBS)/include/opus \
                   -I$(CURDIR)/$(BUILD)

export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)

export _3DSXFLAGS += --smdh=$(CURDIR)/$(TARGET).smdh --romfs=$(CURDIR)/$(ROMFS)

.PHONY: $(BUILD) clean all cia

all: $(BUILD)

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@[ -d $(ROMFS)/gfx ] || mkdir -p $(ROMFS)/gfx
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

cia: $(BUILD)
	@echo banner.bnr
	@bannertool makebanner -i meta/banner.png -a meta/audio.wav -o $(BUILD)/banner.bnr
	@echo icon.icn
	@bannertool makesmdh -s "$(APP_TITLE)" -l "$(APP_DESCRIPTION)" -p "$(APP_AUTHOR)" -i meta/icon.png -o $(BUILD)/icon.icn
	@echo $(TARGET).cia
	@makerom -f cia -DAPP_ENCRYPTED=false -rsf meta/ytm-3ds.rsf -target t -exefslogo \
		-elf $(TARGET).elf -icon $(BUILD)/icon.icn -banner $(BUILD)/banner.bnr \
		-o $(TARGET).cia

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(ROMFS)/gfx/*.t3x $(TARGET).3dsx $(TARGET).cia $(TARGET).elf $(TARGET).smdh

else

DEPENDS := $(OFILES:.o=.d)

$(OUTPUT).3dsx: $(OUTPUT).elf $(OUTPUT).smdh $(addprefix $(TOPDIR)/$(ROMFS)/gfx/,$(T3XFILES))

$(OUTPUT).elf: $(OFILES)

$(OFILES): $(addprefix $(TOPDIR)/$(ROMFS)/gfx/,$(T3XFILES))

$(TOPDIR)/$(ROMFS)/gfx/%.t3x: %.t3s
	@echo $(notdir $<)
	@tex3ds -i $< -H $(CURDIR)/$*.h -d $(CURDIR)/$*.d -o $@

-include $(DEPENDS)

endif
