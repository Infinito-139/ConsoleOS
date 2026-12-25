# Build picodrive.core (Mega Drive / SMS / Game Gear / 32X / Sega CD) as a
# relocatable ARM32 ELF module for ConsoleOS (SD:/cores/picodrive.core).

SRC_DIR     := ../../picodrive
BUILD_DIR   := build/picodrive
OUTPUT      := build/picodrive.core
RETRO_DIR   := ../consoleos/retro
STDLIB_DIR  := ../../circle-stdlib/install/arm-none-circle

CC  := arm-none-eabi-gcc

ARCH_FLAGS := -mcpu=cortex-a53 -marm -mfpu=neon-fp-armv8 -mfloat-abi=hard
OPT_FLAGS  := -O3 -DNDEBUG -fomit-frame-pointer -ffunction-sections -fdata-sections -fno-stack-protector -fno-strict-aliasing -falign-functions=2
WARN_FLAGS := -Wall -Wno-sign-compare -Wno-unused-variable -Wno-unused-function -Wno-unused-parameter -Wno-uninitialized -Wno-overflow -Wno-format -Wno-missing-braces -Wno-implicit-fallthrough

DEFINES := -D__LIBRETRO__ -DCONSOLEOS_CORE -DUSE_LIBRETRO_VFS -DREVISION=\"-consoleos\" \
           -DEMU_F68K -DFAMEC_NO_GOTOS -D_USE_CZ80 \
           -DUSE_TREMOR -DHAVE_ZLIB \
           -DHAVE_STDINT_H -DHAVE_INTTYPES_H -D__STDC_FORMAT_MACROS \
           -DPRId64=\"lld\" -DPRIu64=\"llu\" -DPRIuPTR=\"lu\" \
           -DFRONTEND_SUPPORTS_RGB565 -DARM

INCFLAGS := -I$(SRC_DIR) \
            -I$(SRC_DIR)/zlib \
            -I$(SRC_DIR)/platform/common/tremor \
            -I$(SRC_DIR)/platform/libretro/libretro-common/include \
            -I$(SRC_DIR)/platform/libretro/libretro-common/include/compat \
            -I$(SRC_DIR)/platform/libretro/libretro-common/include/encodings \
            -I$(SRC_DIR)/platform/libretro/libretro-common/include/formats \
            -I$(SRC_DIR)/platform/libretro/libretro-common/include/streams \
            -I$(SRC_DIR)/platform/libretro/libretro-common/include/string \
            -I$(SRC_DIR)/platform/libretro/libretro-common/include/vfs \
            -I$(RETRO_DIR)

CFLAGS := $(ARCH_FLAGS) $(OPT_FLAGS) $(WARN_FLAGS) $(DEFINES) $(INCFLAGS) -std=gnu11

SOURCES_CORE := \
	pico/pico.c pico/cart.c pico/memory.c \
	pico/state.c pico/sek.c pico/z80if.c \
	pico/videoport.c pico/draw2.c pico/draw.c \
	pico/mode4.c pico/misc.c pico/eeprom.c \
	pico/patch.c pico/debug.c pico/media.c \
	pico/sms.c \
	pico/cd/mcd.c pico/cd/memory.c pico/cd/sek.c \
	pico/cd/cdc.c pico/cd/cdd.c pico/cd/cd_image.c \
	pico/cd/cd_parse.c pico/cd/gfx.c pico/cd/gfx_dma.c \
	pico/cd/misc.c pico/cd/pcm.c pico/cd/megasd.c \
	pico/32x/32x.c pico/32x/memory.c pico/32x/draw.c \
	pico/32x/sh2soc.c pico/32x/pwm.c \
	pico/pico/pico.c pico/pico/memory.c pico/pico/xpcm.c \
	pico/carthw/carthw.c pico/carthw/eeprom_spi.c \
	pico/carthw/svp/svp.c pico/carthw/svp/memory.c pico/carthw/svp/ssp16.c \
	pico/sound/sound.c pico/sound/resampler.c \
	pico/sound/sn76496.c pico/sound/ym2612.c \
	pico/sound/ym2413.c pico/sound/vgm.c pico/sound/mix.c \
	cpu/fame/famec.c \
	cpu/cz80/cz80.c \
	cpu/drc/cmn.c \
	cpu/sh2/sh2.c cpu/sh2/mame/sh2pico.c \
	platform/common/mp3.c platform/common/mp3_sync.c platform/common/mp3_drmp3.c \
	platform/common/ogg.c \
	platform/common/tremor/block.c platform/common/tremor/codebook.c \
	platform/common/tremor/floor0.c platform/common/tremor/floor1.c \
	platform/common/tremor/info.c platform/common/tremor/mapping0.c \
	platform/common/tremor/mdct.c platform/common/tremor/registry.c \
	platform/common/tremor/res012.c platform/common/tremor/sharedbook.c \
	platform/common/tremor/synthesis.c platform/common/tremor/window.c \
	platform/common/tremor/vorbisfile.c platform/common/tremor/framing.c \
	platform/common/tremor/bitwise.c \
	zlib/gzio.c zlib/inffast.c zlib/inflate.c zlib/inftrees.c zlib/trees.c \
	zlib/deflate.c zlib/crc32.c zlib/adler32.c zlib/zutil.c zlib/compress.c zlib/uncompr.c \
	unzip/unzip.c \
	platform/libretro/libretro.c \
	platform/libretro/libretro-common/compat/compat_strcasestr.c \
	platform/libretro/libretro-common/compat/compat_strl.c \
	platform/libretro/libretro-common/compat/compat_posix_string.c \
	platform/libretro/libretro-common/compat/fopen_utf8.c \
	platform/libretro/libretro-common/encodings/encoding_utf.c \
	platform/libretro/libretro-common/file/file_path.c \
	platform/libretro/libretro-common/file/file_path_io.c \
	platform/libretro/libretro-common/formats/png/rpng.c \
	platform/libretro/libretro-common/streams/file_stream.c \
	platform/libretro/libretro-common/streams/file_stream_transforms.c \
	platform/libretro/libretro-common/streams/trans_stream.c \
	platform/libretro/libretro-common/streams/trans_stream_pipe.c \
	platform/libretro/libretro-common/streams/trans_stream_zlib.c \
	platform/libretro/libretro-common/string/stdstring.c \
	platform/libretro/libretro-common/time/rtime.c

OBJS_CORE := $(patsubst %.c,$(BUILD_DIR)/%.o,$(SOURCES_CORE))
SHIM_OBJ  := $(BUILD_DIR)/core_shim.o $(BUILD_DIR)/vfs_shim.o $(BUILD_DIR)/picodrive_stubs.o
ALL_OBJS  := $(SHIM_OBJ) $(OBJS_CORE)

LIBGCC := $(shell $(CC) $(ARCH_FLAGS) -print-file-name=libgcc.a)
LIBM   := $(STDLIB_DIR)/lib/libm.a
LIBC   := $(STDLIB_DIR)/lib/libc.a

.PHONY: all clean

all: $(OUTPUT)

$(BUILD_DIR)/core_shim.o: $(RETRO_DIR)/core_shim.c
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) $(OPT_FLAGS) -fno-builtin -fno-tree-loop-distribute-patterns -I$(RETRO_DIR) -std=gnu11 -c -o $@ $<

$(BUILD_DIR)/vfs_shim.o: $(RETRO_DIR)/vfs_shim.c
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) $(OPT_FLAGS) -I$(RETRO_DIR) -std=gnu11 -c -o $@ $<

$(BUILD_DIR)/picodrive_stubs.o: picodrive_stubs.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(OUTPUT): $(ALL_OBJS) $(RETRO_DIR)/core.ld
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) -nostdlib -nostartfiles -Wl,-T,$(RETRO_DIR)/core.ld -Wl,--emit-relocs -Wl,--gc-sections -o $@ $(ALL_OBJS) -Wl,--start-group $(LIBM) $(LIBC) $(LIBGCC) -Wl,--end-group
	@ls -lh $@

clean:
	rm -rf $(BUILD_DIR) $(OUTPUT)
