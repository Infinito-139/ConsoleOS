# Build snes9x2010.core (Super Nintendo) as a ConsoleOS COSC v1 ARM32 module
# loaded dynamically from SD:/cores/snes9x2010.core.

SRC_DIR     := ../../snes9x2010
BUILD_DIR   := build/snes9x2010
OUTPUT      := build/snes9x2010.core
RETRO_DIR   := ../consoleos/retro
STDLIB_DIR  := ../../circle-stdlib/install/arm-none-circle

CC := arm-none-eabi-gcc

ARCH_FLAGS := -mcpu=cortex-a53 -marm -mfpu=neon-fp-armv8 -mfloat-abi=hard
OPT_FLAGS  := -O3 -DNDEBUG -fomit-frame-pointer -ffunction-sections -fdata-sections -fno-stack-protector -fno-strict-aliasing
WARN_FLAGS := -Wall -Wno-sign-compare -Wno-unused-variable -Wno-unused-function -Wno-unused-parameter -Wno-uninitialized -Wno-overflow

CORE_DIR := $(SRC_DIR)
LIBRETRO_COMM_DIR := $(SRC_DIR)/libretro/libretro-common
STATIC_LINKING := 1
HAVE_THREADS := 0

DEFINES := -D__LIBRETRO__ -DSTATIC_LINKING -DINLINE=inline -DARM -DCONSOLEOS_CORE -DHAVE_STDINT_H -DHAVE_INTTYPES_H -D__STDC_FORMAT_MACROS -DPRId64=\"lld\" -DPRIu64=\"llu\" -DPRIuPTR=\"lu\" -DFRONTEND_SUPPORTS_RGB565

INCFLAGS := -I$(SRC_DIR)/libretro \
            -I$(SRC_DIR)/src \
            -I$(LIBRETRO_COMM_DIR)/include \
            -I$(RETRO_DIR)

SOURCES_C := \
	$(SRC_DIR)/src/apu.c \
	$(SRC_DIR)/src/bsx.c \
	$(SRC_DIR)/src/bsflash.c \
	$(SRC_DIR)/src/c4emu.c \
	$(SRC_DIR)/src/cheats.c \
	$(SRC_DIR)/src/controls.c \
	$(SRC_DIR)/src/cpu.c \
	$(SRC_DIR)/src/cpuexec.c \
	$(SRC_DIR)/src/dsp.c \
	$(SRC_DIR)/src/fxemu.c \
	$(SRC_DIR)/src/globals.c \
	$(SRC_DIR)/src/memmap.c \
	$(SRC_DIR)/src/obc1.c \
	$(SRC_DIR)/src/msu1.c \
	$(SRC_DIR)/src/msu1_pack.c \
	$(SRC_DIR)/src/ppu.c \
	$(SRC_DIR)/src/sa1.c \
	$(SRC_DIR)/src/sdd1.c \
	$(SRC_DIR)/src/seta.c \
	$(SRC_DIR)/src/snapshot.c \
	$(SRC_DIR)/src/spc7110.c \
	$(SRC_DIR)/src/srtc.c \
	$(SRC_DIR)/src/tile.c \
	$(SRC_DIR)/src/hwregisters.c \
	$(SRC_DIR)/filter/snes_ntsc.c \
	$(SRC_DIR)/libretro/libretro.c \
	$(LIBRETRO_COMM_DIR)/streams/memory_stream.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_posix_string.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strcasestr.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_snprintf.c \
	$(LIBRETRO_COMM_DIR)/compat/compat_strl.c \
	$(LIBRETRO_COMM_DIR)/compat/fopen_utf8.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_utf.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_crc32.c \
	$(LIBRETRO_COMM_DIR)/encodings/encoding_deflate.c \
	$(LIBRETRO_COMM_DIR)/memmap/memalign.c \
	$(LIBRETRO_COMM_DIR)/file/file_path.c \
	$(LIBRETRO_COMM_DIR)/file/file_path_io.c \
	$(LIBRETRO_COMM_DIR)/streams/file_stream.c \
	$(LIBRETRO_COMM_DIR)/streams/file_stream_transforms.c \
	$(LIBRETRO_COMM_DIR)/string/stdstring.c \
	$(LIBRETRO_COMM_DIR)/string/rstrtod.c \
	$(LIBRETRO_COMM_DIR)/time/rtime.c

CFLAGS := $(ARCH_FLAGS) $(OPT_FLAGS) $(WARN_FLAGS) $(DEFINES) $(INCFLAGS) -std=gnu11

OBJS_C   := $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/%.o,$(SOURCES_C))
SHIM_OBJ := $(BUILD_DIR)/core_shim.o $(BUILD_DIR)/vfs_shim.o $(BUILD_DIR)/snes9x2010_stubs.o
ALL_OBJS := $(SHIM_OBJ) $(OBJS_C)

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

$(BUILD_DIR)/snes9x2010_stubs.o: snes9x2010_stubs.c
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) $(OPT_FLAGS) -std=gnu11 -c -o $@ $<

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(OUTPUT): $(ALL_OBJS) $(RETRO_DIR)/core.ld
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) -nostdlib -nostartfiles -Wl,-T,$(RETRO_DIR)/core.ld -Wl,--emit-relocs -Wl,--gc-sections -o $@ $(ALL_OBJS) -Wl,--start-group $(LIBM) $(LIBC) $(LIBGCC) -Wl,--end-group
	@ls -lh $@

clean:
	rm -rf $(BUILD_DIR) $(OUTPUT)
