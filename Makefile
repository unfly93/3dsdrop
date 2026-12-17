export DEVKITPRO ?= /opt/devkitpro
export DEVKITARM ?= $(DEVKITPRO)/devkitARM

TARGET := localsend3ds-lite
BUILD := build
OUTPUT := output
SOURCES := source
ROMFS := romfs

APP_TITLE := LocalSend 3DS Lite
APP_DESC := LocalSend & NSA Web Receiver
APP_AUTHOR := unfly93

include $(DEVKITARM)/3ds_rules

PORTLIBS ?= $(DEVKITPRO)/portlibs/3ds
LIBCTRU  ?= $(DEVKITPRO)/libctru

ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS := -g -Wall -O2 -mword-relocations -fomit-frame-pointer -ffunction-sections $(ARCH) \
          -I$(PORTLIBS)/include -I$(LIBCTRU)/include -D__3DS__
LDFLAGS := -specs=3dsx.specs -g $(ARCH) -Wl,-Map,$(BUILD)/$(TARGET).map
LIBS := -L$(PORTLIBS)/lib -L$(LIBCTRU)/lib -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -ljansson -lz -lctru -lm

CFILES := $(wildcard $(SOURCES)/*.c)
OFILES := $(patsubst $(SOURCES)/%.c,$(BUILD)/%.o,$(CFILES))

ICON_SRC := $(firstword $(wildcard $(ROMFS)/icon.png $(LIBCTRU)/default_icon.png /home/repos/FBI-cia-bridge/icon.png /home/repos/NSA/icon.png))
RSF_FILE := $(BUILD)/app.rsf
BANNERTOOL := $(shell command -v bannertool 2>/dev/null || find /home/repos /opt/devkitpro -name bannertool -type f 2>/dev/null | head -n 1)
MAKEROM  := $(shell command -v makerom 2>/dev/null || find /home/repos /opt/devkitpro -name makerom -type f 2>/dev/null | head -n 1)

.PHONY: all clean cia
all: $(OUTPUT)/$(TARGET).3dsx cia

$(BUILD):
	@mkdir -p $(BUILD) $(OUTPUT)

$(BUILD)/%.o: $(SOURCES)/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/$(TARGET).elf: $(OFILES)
	$(CC) $(LDFLAGS) $(OFILES) $(LIBS) -o $@

$(BUILD)/$(TARGET).smdh: | $(BUILD)
	@if [ -n "$(ICON_SRC)" ] && [ -f "$(ICON_SRC)" ]; then \
		smdhtool --create "$(APP_TITLE)" "$(APP_DESC)" "$(APP_AUTHOR)" "$(ICON_SRC)" $@; \
	else \
		python3 -c 'import struct,zlib; w,h=48,48; raw=b"".join(b"\x00"+b"\x25\x63\xeb\xff"*w for _ in range(h)); png=b"\x89PNG\r\n\x1a\n"+struct.pack(">I4sIIBBBBB",13,b"IHDR",w,h,8,6,0,0,0)+struct.pack(">I4s",len(zlib.compress(raw)),b"IDAT")+zlib.compress(raw)+struct.pack(">I4s",zlib.crc32(zlib.compress(raw))&0xffffffff,b"IDAT")+struct.pack(">I4sI",0,b"IEND",zlib.crc32(b"IEND")&0xffffffff); open("$(BUILD)/fallback_icon.png","wb").write(png)'; \
		smdhtool --create "$(APP_TITLE)" "$(APP_DESC)" "$(APP_AUTHOR)" "$(BUILD)/fallback_icon.png" $@; \
	fi

$(OUTPUT)/$(TARGET).3dsx: $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).smdh
	3dsxtool $< $@ --smdh=$(BUILD)/$(TARGET).smdh --romfs=$(ROMFS)
	@echo "[OK] Built $@"

cia: $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).smdh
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
