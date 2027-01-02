export DEVKITPRO ?= /opt/devkitpro
export DEVKITARM ?= $(DEVKITPRO)/devkitARM

TARGET := 3dsdrop
BUILD := build
OUTPUT := output
SOURCES := source
ROMFS := romfs

APP_TITLE := 3DSDrop
APP_DESC := All-in-One 3DS Transfer & CIA Installer
APP_AUTHOR := unfly93

include $(DEVKITARM)/3ds_rules

CTR_I18N_DIR        := third_party/ctr-i18n
CTR_I18N_ENABLE_3DS := 1
CTR_I18N_ENABLE_C2D := 0
include $(CTR_I18N_DIR)/ctr_i18n.mk

CTR_FONT12_DIR        := third_party/ctr-font12
CTR_FONT12_ENABLE_GPU := 1
include $(CTR_FONT12_DIR)/ctr_font12.mk

CTR_TRANSFER_DIR         := third_party/ctr-transfer
CTR_TRANSFER_ENABLE_PIPE := 1
CTR_TRANSFER_ENABLE_CIA  := 1
CTR_TRANSFER_ENABLE_NET  := 1
include $(CTR_TRANSFER_DIR)/ctr_transfer.mk

I18N_IDS_H  := $(BUILD)/app_i18n_ids.h
I18N_DATA_C := $(BUILD)/app_i18n_data.c

SHBIN_H     := $(BUILD)/ctr_font12_vshader_shbin.h
SHBIN_O     := $(BUILD)/ctr_font12_vshader_shbin.o

PORTLIBS ?= $(DEVKITPRO)/portlibs/3ds
LIBCTRU  ?= $(DEVKITPRO)/libctru

ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS := -std=gnu11 -g -Wall -O2 -mword-relocations -fomit-frame-pointer -ffunction-sections $(ARCH) \
          $(CTR_I18N_INCLUDES) $(CTR_FONT12_INCLUDES) $(CTR_TRANSFER_INCLUDES) -I$(BUILD) -I$(PORTLIBS)/include -I$(LIBCTRU)/include -D__3DS__
LDFLAGS := -specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(BUILD)/$(TARGET).map
LIBS := -L$(PORTLIBS)/lib -L$(LIBCTRU)/lib -lcitro3d -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -ljansson -lz -lctru -lm

CFILES := $(wildcard $(SOURCES)/*.c)
OFILES := $(patsubst $(SOURCES)/%.c,$(BUILD)/%.o,$(CFILES))
I18N_LIB_OBJS := $(patsubst %.c,$(BUILD)/i18n_%.o,$(notdir $(CTR_I18N_SRCS)))
FONT12_LIB_OBJS := $(patsubst %.c,$(BUILD)/f12_%.o,$(notdir $(CTR_FONT12_SRCS)))
TRANSFER_LIB_OBJS := $(patsubst %.c,$(BUILD)/tr_%.o,$(notdir $(CTR_TRANSFER_SRCS)))
I18N_DATA_OBJ := $(BUILD)/app_i18n_data.o
ALL_OBJS := $(OFILES) $(I18N_LIB_OBJS) $(FONT12_LIB_OBJS) $(TRANSFER_LIB_OBJS) $(I18N_DATA_OBJ) $(SHBIN_O)
ROMFS_FILES := $(shell find $(ROMFS) -type f 2>/dev/null)

vpath %.c $(sort $(dir $(CTR_I18N_SRCS) $(CTR_FONT12_SRCS) $(CTR_TRANSFER_SRCS)))

ICON_SRC := $(firstword $(wildcard $(ROMFS)/icon.png $(LIBCTRU)/default_icon.png /home/repos/FBI-cia-bridge/icon.png /home/repos/NSA/icon.png))
RSF_FILE := app.rsf
BANNERTOOL := $(shell command -v bannertool 2>/dev/null || find /home/3ds-homebrew /home/repos /opt/devkitpro -name bannertool -type f 2>/dev/null | head -n 1)
MAKEROM  := $(shell command -v makerom 2>/dev/null || find /home/3ds-homebrew /home/repos /opt/devkitpro -name makerom -type f 2>/dev/null | head -n 1)

.PHONY: all clean cia check-i18n test-gpu
all: $(OUTPUT)/$(TARGET).3dsx cia

$(eval $(call ctr_i18n_codegen,locales,$(I18N_IDS_H),$(I18N_DATA_C),STR_,en zh-CN zh-TW ja,g_app_i18n_table))
$(eval $(call ctr_font12_shader,$(BUILD)))

check-i18n:
	$(CTR_I18N_PYTHON) $(CTR_I18N_GEN) --locales-dir locales --check

test-gpu: | $(BUILD)
	gcc -std=c11 -Wall -Wextra -Werror $(CTR_FONT12_INCLUDES) tests/test_gpu_atlas.c $(CTR_FONT12_DIR)/src/core/ctr_font12_core.c -o $(BUILD)/test_gpu_atlas -lm
	$(BUILD)/test_gpu_atlas

$(BUILD):
	@mkdir -p $(BUILD)

$(OUTPUT):
	@mkdir -p $(OUTPUT)

$(BUILD)/%.o: $(SOURCES)/%.c $(I18N_IDS_H) | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/i18n_%.o: %.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/f12_%.o: %.c $(SHBIN_H) | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/tr_%.o: %.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(I18N_DATA_OBJ): $(I18N_DATA_C) | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/$(TARGET).elf: $(ALL_OBJS)
	$(CC) $(LDFLAGS) $(ALL_OBJS) $(LIBS) -o $@

$(BUILD)/$(TARGET).smdh: | $(BUILD)
	@if [ -n "$(ICON_SRC)" ] && [ -f "$(ICON_SRC)" ]; then \
		smdhtool --create "$(APP_TITLE)" "$(APP_DESC)" "$(APP_AUTHOR)" "$(ICON_SRC)" $@; \
	else \
		python3 -c 'import struct,zlib; w,h=48,48; raw=b"".join(b"\x00"+b"\x25\x63\xeb\xff"*w for _ in range(h)); png=b"\x89PNG\r\n\x1a\n"+struct.pack(">I4sIIBBBBB",13,b"IHDR",w,h,8,6,0,0,0)+struct.pack(">I4s",len(zlib.compress(raw)),b"IDAT")+zlib.compress(raw)+struct.pack(">I4s",zlib.crc32(zlib.compress(raw))&0xffffffff,b"IDAT")+struct.pack(">I4sI",0,b"IEND",zlib.crc32(b"IEND")&0xffffffff); open("$(BUILD)/fallback_icon.png","wb").write(png)'; \
		smdhtool --create "$(APP_TITLE)" "$(APP_DESC)" "$(APP_AUTHOR)" "$(BUILD)/fallback_icon.png" $@; \
	fi

$(OUTPUT)/$(TARGET).3dsx: $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).smdh $(ROMFS_FILES) | $(OUTPUT)
	3dsxtool $< $@ --smdh=$(BUILD)/$(TARGET).smdh --romfs=$(ROMFS)
	@echo "[OK] Built $@"

cia: $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).smdh | $(OUTPUT)
ifneq ($(strip $(MAKEROM)),)
ifneq ($(strip $(RSF_FILE)),)
	@BANNER_OPT=""; \
	if [ -n "$(BANNERTOOL)" ] && [ -f banner.png ]; then \
		python3 -c 'import wave; w=wave.open("$(BUILD)/silent.wav","wb"); w.setnchannels(1); w.setsampwidth(2); w.setframerate(22050); w.writeframes(b"\x00\x00"*2205); w.close()'; \
		$(BANNERTOOL) makebanner -i banner.png -a $(BUILD)/silent.wav -o $(BUILD)/banner.bnr && BANNER_OPT="-banner $(BUILD)/banner.bnr"; \
	fi; \
	$(MAKEROM) -f cia -o $(OUTPUT)/$(TARGET).cia -elf $(BUILD)/$(TARGET).elf -rsf $(RSF_FILE) \
	           -target t -exefslogo -icon $(BUILD)/$(TARGET).smdh $$BANNER_OPT \
	           && ls -lh $(OUTPUT)/$(TARGET).*
endif
endif

clean:
	rm -rf $(BUILD) $(OUTPUT)
