# Build mgba.core (Game Boy Advance / GB / GBC) as a relocatable ARM32 ELF
# module for ConsoleOS (loaded dynamically from SD:/cores/mgba.core).

SRC_DIR     := ../../mgba
BUILD_DIR   := build/mgba
OUTPUT      := build/mgba.core
RETRO_DIR   := ../consoleos/retro
STDLIB_DIR  := ../../circle-stdlib/install/arm-none-circle

CC  := arm-none-eabi-gcc

ARCH_FLAGS := -mcpu=cortex-a53 -marm -mfpu=neon-fp-armv8 -mfloat-abi=hard
OPT_FLAGS  := -O3 -DNDEBUG -fomit-frame-pointer -ffunction-sections -fdata-sections -fno-stack-protector -fno-strict-aliasing
WARN_FLAGS := -Wall -Wno-sign-compare -Wno-unused-variable -Wno-unused-function -Wno-unused-parameter -Wno-uninitialized -Wno-overflow -Wno-format

DEFINES := -D__LIBRETRO__ -D_GNU_SOURCE -DCONSOLEOS_CORE -DMGBA_STANDALONE \
           -DCOLOR_16_BIT -DCOLOR_5_6_5 -DDISABLE_THREADING \
           -DM_CORE_GBA -DM_CORE_GB -DMINIMAL_CORE=2 \
           -DENABLE_VFS -DENABLE_VFS_FILE \
           -DHAVE_STRDUP -DHAVE_STRNDUP -DHAVE_LOCALE -DHAVE_STRTOF_L -DHAVE_LOCALTIME_R \
           -DHAVE_STDINT_H -DHAVE_INTTYPES_H -D__STDC_FORMAT_MACROS \
           -DPRId64=\"lld\" -DPRIu64=\"llu\" -DPRIuPTR=\"lu\" \
           -DPATH_MAX=4096 -DM_PI=3.14159265358979323846 \
           -DFRONTEND_SUPPORTS_RGB565 -DARM

INCFLAGS := -Imgba_gen \
            -I$(SRC_DIR)/include \
            -I$(SRC_DIR)/src \
            -I$(SRC_DIR)/src/platform/libretro \
            -I$(RETRO_DIR)

CFLAGS := $(ARCH_FLAGS) $(OPT_FLAGS) $(WARN_FLAGS) $(DEFINES) $(INCFLAGS) -std=gnu99

SOURCES_CORE := \
	src/core/bitmap-cache.c \
	src/core/cache-set.c \
	src/core/cheats.c \
	src/core/config.c \
	src/core/core.c \
	src/core/directories.c \
	src/core/interface.c \
	src/core/lockstep.c \
	src/core/log.c \
	src/core/map-cache.c \
	src/core/serialize.c \
	src/core/sync.c \
	src/core/thread.c \
	src/core/tile-cache.c \
	src/core/timing.c \
	src/arm/arm.c \
	src/arm/decoder-arm.c \
	src/arm/decoder-thumb.c \
	src/arm/decoder.c \
	src/arm/isa-arm.c \
	src/arm/isa-thumb.c \
	src/sm83/decoder.c \
	src/sm83/isa-sm83.c \
	src/sm83/sm83.c \
	src/gba/audio.c \
	src/gba/bios.c \
	src/gba/cheats.c \
	src/gba/cheats/codebreaker.c \
	src/gba/cheats/gameshark.c \
	src/gba/cheats/parv3.c \
	src/gba/cart/ereader.c \
	src/gba/cart/gpio.c \
	src/gba/cart/matrix.c \
	src/gba/cart/unlicensed.c \
	src/gba/cart/vfame.c \
	src/gba/core.c \
	src/gba/dma.c \
	src/gba/extra/battlechip.c \
	src/gba/extra/proxy.c \
	src/gba/gba.c \
	src/gba/hle-bios.c \
	src/gba/input.c \
	src/gba/io.c \
	src/gba/memory.c \
	src/gba/overrides.c \
	src/gba/renderers/cache-set.c \
	src/gba/renderers/common.c \
	src/gba/renderers/software-bg.c \
	src/gba/renderers/software-mode0.c \
	src/gba/renderers/software-obj.c \
	src/gba/renderers/video-software.c \
	src/gba/savedata.c \
	src/gba/serialize.c \
	src/gba/sharkport.c \
	src/gba/sio.c \
	src/gba/sio/gbp.c \
	src/gba/sio/lockstep.c \
	src/gba/timer.c \
	src/gba/video.c \
	src/gb/audio.c \
	src/gb/cheats.c \
	src/gb/core.c \
	src/gb/extra/proxy.c \
	src/gb/gb.c \
	src/gb/input.c \
	src/gb/io.c \
	src/gb/mbc.c \
	src/gb/mbc/huc-3.c \
	src/gb/mbc/licensed.c \
	src/gb/mbc/mbc.c \
	src/gb/mbc/pocket-cam.c \
	src/gb/mbc/tama5.c \
	src/gb/mbc/unlicensed.c \
	src/gb/memory.c \
	src/gb/overrides.c \
	src/gb/renderers/cache-set.c \
	src/gb/renderers/software.c \
	src/gb/serialize.c \
	src/gb/sio.c \
	src/gb/sio/lockstep.c \
	src/gb/sio/printer.c \
	src/gb/timer.c \
	src/gb/video.c \
	src/util/audio-buffer.c \
	src/util/circle-buffer.c \
	src/util/configuration.c \
	src/util/convolve.c \
	src/util/crc32.c \
	src/util/elf-read.c \
	src/util/formatting.c \
	src/util/gbk-table.c \
	src/util/geometry.c \
	src/util/hash.c \
	src/util/image.c \
	src/util/md5.c \
	src/util/memory.c \
	src/util/patch.c \
	src/util/patch-fast.c \
	src/util/patch-ips.c \
	src/util/patch-ups.c \
	src/util/ring-fifo.c \
	src/util/sha1.c \
	src/util/string.c \
	src/util/table.c \
	src/util/text-codec.c \
	src/util/vector.c \
	src/util/vfs.c \
	src/util/vfs/vfs-mem.c \
	src/util/vfs/vfs-fifo.c \
	src/util/vfs/vfs-file.c \
	src/third-party/inih/ini.c \
	src/platform/libretro/libretro.c \
	src/platform/libretro/libretro-audio.c \
	src/platform/libretro/libretro-vfs.c

OBJS_CORE := $(patsubst %.c,$(BUILD_DIR)/%.o,$(SOURCES_CORE))
SHIM_OBJ  := $(BUILD_DIR)/core_shim.o $(BUILD_DIR)/vfs_shim.o $(BUILD_DIR)/mgba_version.o $(BUILD_DIR)/mgba_stubs.o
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

$(BUILD_DIR)/mgba_version.o: mgba_version.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/mgba_stubs.o: mgba_stubs.c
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
