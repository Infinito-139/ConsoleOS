# Build mupen32_soft.core ("Nintendo 32" - lightweight HLE software + NEON RDP)
# Reuses parallel-n64's ARM32 NEW_DYNAREC=3 and RSP HLE emitters (rdp_emit_*.c),
# replacing angrylion's n64video.c with ConsoleOS's compact n32_soft_rdp.c.

ROOT_DIR    := ../../parallel-n64
BUILD_DIR   := build/mupen32_soft
OUTPUT      := build/mupen32_soft.core
RETRO_DIR   := ../consoleos/retro
STDLIB_DIR  := ../../circle-stdlib/install/arm-none-circle

CC  := arm-none-eabi-gcc
CXX := arm-none-eabi-g++

ARCH_FLAGS := -mcpu=cortex-a53 -marm -mfpu=neon-fp-armv8 -mfloat-abi=hard
OPT_FLAGS  := -O3 -ffast-math -DNDEBUG -fomit-frame-pointer -ffunction-sections -fdata-sections -fno-stack-protector -fno-strict-aliasing
WARN_FLAGS := -Wall -Wno-sign-compare -Wno-unused-variable -Wno-unused-function -Wno-unused-parameter -Wno-uninitialized -Wno-overflow -Wno-format -Wno-missing-braces -Wno-implicit-fallthrough -Wno-incompatible-pointer-types -Wno-nonnull

HAVE_OPENGL     := 0
HAVE_OPENGLES   := 0
HAVE_OPENGLES2  := 0
HAVE_OPENGLES3  := 0
HAVE_PARALLEL   := 0
HAVE_GLIDEN64   := 0
HAVE_THR_AL     := 1
HAVE_RDP_DUMP   := 0
HAVE_NEON       := 1
WITH_DYNAREC    := arm
STATIC_LINKING  := 1
ENABLE_64BIT_HACKS := 0

include $(ROOT_DIR)/Makefile.common

SOURCES_C   := $(filter-out %vfs_implementation.c %rthreads.c %retro_eventcount.c %mupen64plus-video-angrylion/n64video.c,$(SOURCES_C))
SOURCES_C   += $(ROOT_DIR)/libretro-common/streams/file_stream.c \
               $(ROOT_DIR)/libretro-common/file/file_path.c \
               $(ROOT_DIR)/libretro-common/file/file_path_io.c \
               $(ROOT_DIR)/libretro-common/compat/compat_posix_string.c \
               $(ROOT_DIR)/libretro-common/compat/compat_strl.c \
               $(ROOT_DIR)/libretro-common/compat/fopen_utf8.c \
               $(ROOT_DIR)/libretro-common/encodings/encoding_utf.c
SOURCES_C   := $(sort $(SOURCES_C))
SOURCES_CXX := $(sort $(SOURCES_CXX))
SOURCES_ASM := $(sort $(SOURCES_ASM))

DEFINES := -D__LIBRETRO__ -DCONSOLEOS_CORE -DMUPEN32_SOFT_RDP -DARM -DNO_OPENGL \
           -D__arm__ -D__ARM_NEON__ -D__ARM_NEON \
           -DNO_ASM -DM64P_COMPONENT_API=1 \
           -DHAVE_THR_AL -DFRONTEND_SUPPORTS_RGB565 \
           -DHAVE_STDINT_H -DHAVE_INTTYPES_H -D__STDC_FORMAT_MACROS \
           -DPRId64=\"lld\" -DPRIu64=\"llu\" -DPRIx64=\"llx\" -DPRIX64=\"llX\" -DPRIuPTR=\"lu\" \
           -D_GNU_SOURCE -DSTATIC_LINKING -DPARALLEL_N64_VERSION=\"mupen32_soft\" \
           $(DYNAFLAGS)

COMMON_FLAGS := $(ARCH_FLAGS) $(OPT_FLAGS) $(WARN_FLAGS) $(DEFINES) $(INCFLAGS) -I$(RETRO_DIR)
CFLAGS   := $(COMMON_FLAGS) -std=gnu11
CXXFLAGS := $(COMMON_FLAGS) -std=gnu++11 -fno-exceptions -fno-rtti
ASFLAGS  := $(ARCH_FLAGS) $(DEFINES) $(INCFLAGS)

OBJS_C   := $(patsubst $(ROOT_DIR)/%.c,$(BUILD_DIR)/%.o,$(SOURCES_C))
OBJS_CXX := $(patsubst $(ROOT_DIR)/%.cpp,$(BUILD_DIR)/%.o,$(SOURCES_CXX))
OBJS_ASM := $(patsubst $(ROOT_DIR)/%.S,$(BUILD_DIR)/%.o,$(SOURCES_ASM))
SHIM_OBJ := $(BUILD_DIR)/core_shim.o $(BUILD_DIR)/vfs_shim.o $(BUILD_DIR)/mupen64plus_stubs.o $(BUILD_DIR)/n32_soft_rdp.o
ALL_OBJS := $(SHIM_OBJ) $(OBJS_C) $(OBJS_CXX) $(OBJS_ASM)

LIBSTDCXX := $(shell $(CXX) $(ARCH_FLAGS) -print-file-name=libstdc++.a)
LIBGCC    := $(shell $(CC) $(ARCH_FLAGS) -print-file-name=libgcc.a)
LIBM      := $(STDLIB_DIR)/lib/libm.a
LIBC      := $(STDLIB_DIR)/lib/libc.a

.PHONY: all clean

all: $(OUTPUT)

$(BUILD_DIR)/core_shim.o: $(RETRO_DIR)/core_shim.c
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) $(OPT_FLAGS) -fno-builtin -fno-tree-loop-distribute-patterns -I$(RETRO_DIR) -std=gnu11 -c -o $@ $<

$(BUILD_DIR)/vfs_shim.o: $(RETRO_DIR)/vfs_shim.c
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) $(OPT_FLAGS) -I$(RETRO_DIR) -std=gnu11 -c -o $@ $<

$(BUILD_DIR)/mupen64plus_stubs.o: mupen64plus_stubs.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/n32_soft_rdp.o: n32_soft_rdp.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/%.o: $(ROOT_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/%.o: $(ROOT_DIR)/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(BUILD_DIR)/%.o: $(ROOT_DIR)/%.S
	@mkdir -p $(dir $@)
	$(CC) $(ASFLAGS) -c -o $@ $<

$(OUTPUT): $(ALL_OBJS) $(RETRO_DIR)/core.ld
	@mkdir -p $(dir $@)
	$(CXX) $(ARCH_FLAGS) -nostdlib -nostartfiles -Wl,-T,$(RETRO_DIR)/core.ld -Wl,--emit-relocs -Wl,--gc-sections -o $@ $(ALL_OBJS) -Wl,--start-group $(LIBSTDCXX) $(LIBM) $(LIBC) $(LIBGCC) -Wl,--end-group
	@ls -lh $@

clean:
	rm -rf $(BUILD_DIR) $(OUTPUT)
