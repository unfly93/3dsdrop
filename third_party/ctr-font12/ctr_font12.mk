# ctr-font12 Makefile integration snippet
#
# Usage in your Nintendo 3DS project Makefile:
#
#   CTR_FONT12_DIR        := path/to/ctr-font12
#   CTR_FONT12_ENABLE_GPU ?= 1
#   include $(CTR_FONT12_DIR)/ctr_font12.mk
#
# Exposed variables:
#   CTR_FONT12_INCLUDES   -> Include flags (-I...)
#   CTR_FONT12_SRCS       -> Selected C source files (core + optional citro3d GPU backend)
#   CTR_FONT12_VSHADER    -> Path to ctr_font12_vshader.v.pica
#   CTR_FONT12_BAKER      -> Path to tools/bake_fnt12.py
#
# Optional shader rule macro (place AFTER your default 'all:' target):
#   $(eval $(call ctr_font12_shader,build))
# Defines build/ctr_font12_vshader_shbin.h and build/ctr_font12_vshader_shbin.o.

CTR_FONT12_DIR        ?= $(patsubst %/,%,$(dir $(lastword $(MAKEFILE_LIST))))
CTR_FONT12_ENABLE_GPU ?= 1
CTR_FONT12_PICASSO    ?= $(DEVKITPRO)/tools/bin/picasso
CTR_FONT12_BIN2S      ?= $(DEVKITPRO)/tools/bin/bin2s

CTR_FONT12_INCLUDES   := -I$(CTR_FONT12_DIR)/include
CTR_FONT12_VSHADER    := $(CTR_FONT12_DIR)/src/3ds/ctr_font12_vshader.v.pica
CTR_FONT12_BAKER      := $(CTR_FONT12_DIR)/tools/bake_fnt12.py

CTR_FONT12_SRCS       := $(CTR_FONT12_DIR)/src/core/ctr_font12_core.c
ifeq ($(CTR_FONT12_ENABLE_GPU),1)
CTR_FONT12_SRCS       += $(CTR_FONT12_DIR)/src/3ds/ctr_font12_gpu.c
endif

# Usage: $(call ctr_font12_shader,<build_dir>)
define ctr_font12_shader
$(1)/ctr_font12_vshader.shbin: $(CTR_FONT12_VSHADER) | $(1)
	$(CTR_FONT12_PICASSO) -o $$@ $$<

$(1)/ctr_font12_vshader_shbin.s $(1)/ctr_font12_vshader_shbin.h: $(1)/ctr_font12_vshader.shbin | $(1)
	$(CTR_FONT12_BIN2S) -a 4 -H $(1)/ctr_font12_vshader_shbin.h $$< > $(1)/ctr_font12_vshader_shbin.s && printf '\n' >> $(1)/ctr_font12_vshader_shbin.s

$(1)/ctr_font12_vshader_shbin.o: $(1)/ctr_font12_vshader_shbin.s | $(1)
	$$(CC) $$(ARCH) -c $$< -o $$@
endef
