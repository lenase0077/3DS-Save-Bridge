ifeq ($(strip $(DEVKITARM)),)
$(error "Please set DEVKITARM. Install devkitPro with libctru first.")
endif

include $(DEVKITARM)/3ds_rules

TARGET := savebridge
BUILD := build
SOURCES := source
INCLUDES := include

ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS := -g -Wall -Wextra -O2 -mword-relocations -ffunction-sections $(ARCH)
CFLAGS += -I$(CTRULIB)/include -D__3DS__
LDFLAGS := -specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map) -L$(CTRULIB)/lib
LIBS := -lctru -lm

ifneq ($(BUILD),$(notdir $(CURDIR)))
export OUTPUT := $(CURDIR)/$(TARGET)
export VPATH := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR := $(CURDIR)/$(BUILD)
export INCLUDES := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir))
export TOPDIR := $(CURDIR)
export LD := $(CC)

export CFLAGS := $(CFLAGS) $(INCLUDES)
export LDFLAGS := $(LDFLAGS)
export LIBS := $(LIBS)

.PHONY: all clean
all: $(BUILD)

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@rm -rf $(BUILD) $(TARGET).3dsx $(TARGET).elf $(TARGET).smdh
else
DEPENDS := $(OBJECTS:.o=.d)
SOURCES_C := $(notdir $(wildcard $(VPATH)/*.c))
OBJECTS := $(SOURCES_C:.c=.o)
export OFILES := $(OBJECTS)

.PHONY: all
all: $(OUTPUT).3dsx

$(OUTPUT).3dsx: $(OUTPUT).elf
$(OUTPUT).elf: $(OBJECTS)

-include $(DEPENDS)
endif
