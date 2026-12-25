# Build pcsx_rearmed.core (PlayStation 1) with ARM32 ari64 dynarec + NEON GPU
# as a relocatable ARM32 ELF module for ConsoleOS (SD:/cores/pcsx_rearmed.core).

SRC_DIR     := ../../pcsx_rearmed
BUILD_DIR   := build/pcsx_rearmed
OUTPUT      := build/pcsx_rearmed.core
RETRO_DIR   := ../consoleos/retro
STDLIB_DIR  := ../../circle-stdlib/install/arm-none-circle

CC  := arm-none-eabi-gcc

ARCH_FLAGS := -mcpu=cortex-a53 -marm -mfpu=neon-fp-armv8 -mfloat-abi=hard
OPT_FLAGS  := -O3 -DNDEBUG -fomit-frame-pointer -ffunction-sections -fdata-sections -fno-stack-protector -fno-strict-aliasing
WARN_FLAGS := -Wall -Wno-sign-compare -Wno-unused-variable -Wno-unused-function -Wno-unused-parameter -Wno-uninitialized -Wno-overflow -Wno-format -Wno-missing-braces -Wno-implicit-fallthrough -Wno-nonnull -Wno-incompatible-pointer-types

DEFINES := -D__LIBRETRO__ -DCONSOLEOS_CORE -DARM \
           -DP_HAVE_MMAP=0 -DP_HAVE_POSIX_MEMALIGN=1 -DDISABLE_MEM_LUTS=0 \
           -DNO_DYLIB -DFRONTEND_SUPPORTS_RGB565 \
           -DUSE_LIBRETRO_VFS -DHAVE_LIBRETRO \
           -DGPU_NEON -DBUILTIN_GPU_NEON -DNEON_BUILD -DTEXTURE_CACHE_4BPP -DTEXTURE_CACHE_8BPP \
           -DUSE_MINIZ -DHAVE_CHD -DDRC_BASE_ADDR_DYNAMIC=1 \
           -DHAVE_STDINT_H -DHAVE_INTTYPES_H -D__STDC_FORMAT_MACROS \
           -DPRId64=\"lld\" -DPRIu64=\"llu\" -DPRIuPTR=\"lu\" \
           -D_GNU_SOURCE

INCFLAGS := -Ipcsx_gen \
            -I$(SRC_DIR)/include \
            -I$(SRC_DIR) \
            -I$(SRC_DIR)/frontend \
            -I$(SRC_DIR)/deps/libretro-common/include \
            -I$(SRC_DIR)/deps/libchdr/include \
            -I$(SRC_DIR)/deps/libchdr/deps/lzma-26.02/include \
            -I$(SRC_DIR)/deps/libchdr/deps/zstd-1.5.7 \
            -I$(SRC_DIR)/deps/libchdr/deps/miniz-3.1.2 \
            -I$(SRC_DIR)/libpcsxcore \
            -I$(RETRO_DIR)

CFLAGS  := $(ARCH_FLAGS) $(OPT_FLAGS) $(WARN_FLAGS) $(DEFINES) $(INCFLAGS) -std=gnu11
ASFLAGS := $(ARCH_FLAGS) $(DEFINES) $(INCFLAGS)

SOURCES_C := \
	libpcsxcore/cdriso.c \
	libpcsxcore/cdrom.c \
	libpcsxcore/cdrom-async.c \
	libpcsxcore/cheat.c \
	libpcsxcore/database.c \
	libpcsxcore/decode_xa.c \
	libpcsxcore/mdec.c \
	libpcsxcore/misc.c \
	libpcsxcore/plugins.c \
	libpcsxcore/ppf.c \
	libpcsxcore/psxbios.c \
	libpcsxcore/psxcommon.c \
	libpcsxcore/psxcounters.c \
	libpcsxcore/psxdma.c \
	libpcsxcore/psxhw.c \
	libpcsxcore/psxinterpreter.c \
	libpcsxcore/psxmem.c \
	libpcsxcore/psxevents.c \
	libpcsxcore/r3000a.c \
	libpcsxcore/sio.c \
	libpcsxcore/spu.c \
	libpcsxcore/gpu.c \
	libpcsxcore/pad.c \
	libpcsxcore/gte.c \
	libpcsxcore/gte_nf.c \
	libpcsxcore/gte_divider.c \
	libpcsxcore/new_dynarec/new_dynarec.c \
	libpcsxcore/new_dynarec/pcsxmem.c \
	libpcsxcore/new_dynarec/emu_if.c \
	plugins/dfsound/dma.c \
	plugins/dfsound/freeze.c \
	plugins/dfsound/registers.c \
	plugins/dfsound/spu.c \
	plugins/dfsound/out.c \
	plugins/dfsound/nullsnd.c \
	plugins/gpulib/gpu.c \
	plugins/gpulib/vout_pl.c \
	plugins/gpulib/prim.c \
	plugins/gpu_neon/psx_gpu_if.c \
	frontend/main.c \
	frontend/plugin.c \
	frontend/cspace.c \
	frontend/libretro.c \
	deps/libchdr/src/libchdr_bitstream.c \
	deps/libchdr/src/libchdr_cdrom.c \
	deps/libchdr/src/libchdr_chd.c \
	deps/libchdr/src/libchdr_codec_cdfl.c \
	deps/libchdr/src/libchdr_codec_cdlz.c \
	deps/libchdr/src/libchdr_codec_cdzl.c \
	deps/libchdr/src/libchdr_codec_cdzs.c \
	deps/libchdr/src/libchdr_codec_flac.c \
	deps/libchdr/src/libchdr_codec_huff.c \
	deps/libchdr/src/libchdr_codec_lzma.c \
	deps/libchdr/src/libchdr_codec_zlib.c \
	deps/libchdr/src/libchdr_codec_zstd.c \
	deps/libchdr/src/libchdr_flac.c \
	deps/libchdr/src/libchdr_huffman.c \
	deps/libchdr/deps/lzma-26.02/src/LzmaDec.c \
	deps/libchdr/deps/zstd-1.5.7/zstddeclib.c \
	deps/libchdr/deps/miniz-3.1.2/miniz.c \
	deps/libretro-common/compat/compat_strl.c \
	deps/libretro-common/compat/compat_posix_string.c \
	deps/libretro-common/compat/compat_strcasestr.c \
	deps/libretro-common/compat/fopen_utf8.c \
	deps/libretro-common/encodings/encoding_utf.c \
	deps/libretro-common/file/file_path.c \
	deps/libretro-common/file/file_path_io.c \
	deps/libretro-common/streams/file_stream.c \
	deps/libretro-common/streams/file_stream_transforms.c \
	deps/libretro-common/streams/memory_stream.c \
	deps/libretro-common/string/stdstring.c \
	deps/libretro-common/time/rtime.c

SOURCES_S := \
	libpcsxcore/gte_arm.S \
	libpcsxcore/gte_nf_arm.S \
	libpcsxcore/gte_neon.S \
	libpcsxcore/gte_nf_neon.S \
	libpcsxcore/new_dynarec/linkage_arm.S \
	plugins/dfsound/arm_utils.S \
	plugins/gpu_neon/psx_gpu/psx_gpu_arm_neon.S

OBJS_C   := $(patsubst %.c,$(BUILD_DIR)/%.o,$(SOURCES_C))
OBJS_S   := $(patsubst %.S,$(BUILD_DIR)/%.o,$(SOURCES_S))
SHIM_OBJ := $(BUILD_DIR)/core_shim.o $(BUILD_DIR)/vfs_shim.o $(BUILD_DIR)/pcsx_rearmed_stubs.o
ALL_OBJS := $(SHIM_OBJ) $(OBJS_C) $(OBJS_S)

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

$(BUILD_DIR)/pcsx_rearmed_stubs.o: pcsx_rearmed_stubs.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/libpcsxcore/new_dynarec/new_dynarec.o: $(SRC_DIR)/libpcsxcore/new_dynarec/new_dynarec.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O3,$(CFLAGS)) -O2 -c -o $@ $<

$(BUILD_DIR)/deps/libchdr/deps/miniz-3.1.2/miniz.o: $(SRC_DIR)/deps/libchdr/deps/miniz-3.1.2/miniz.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DMINIZ_NO_ARCHIVE_APIS -c -o $@ $<

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.S
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -c -o $@ $<

$(OUTPUT): $(ALL_OBJS) $(RETRO_DIR)/core.ld
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) -nostdlib -nostartfiles -Wl,-T,$(RETRO_DIR)/core.ld -Wl,--emit-relocs -Wl,--gc-sections -o $@ $(ALL_OBJS) -Wl,--start-group $(LIBM) $(LIBC) $(LIBGCC) -Wl,--end-group
	@ls -lh $@

clean:
	rm -rf $(BUILD_DIR) $(OUTPUT)
