# Build stella2014.core (Atari 2600) as a position-independent ARM32 ELF module
# for ConsoleOS (loaded dynamically from SD:/cores/stella2014.core).

SRC_DIR     := ../../stella2014-libretro
BUILD_DIR   := build/stella2014
OUTPUT      := build/stella2014.core
RETRO_DIR   := ../consoleos/retro
STDLIB_DIR  := ../../circle-stdlib/install/arm-none-circle

CC  := arm-none-eabi-gcc
CXX := arm-none-eabi-g++
LD  := arm-none-eabi-ld

ARCH_FLAGS := -mcpu=cortex-a53 -marm -mfpu=neon-fp-armv8 -mfloat-abi=hard
OPT_FLAGS  := -O3 -DNDEBUG -fomit-frame-pointer -ffunction-sections -fdata-sections -fno-stack-protector
WARN_FLAGS := -Wall -Wno-sign-compare -Wno-unused-variable -Wno-unused-function -Wno-uninitialized -Wno-strict-aliasing -Wno-overflow -fno-strict-overflow

CORE_DIR     := $(SRC_DIR)/stella
LIBRETRO_DIR := $(SRC_DIR)

DEFINES := -D__LIBRETRO__ -DTHUMB_SUPPORT -DCONSOLEOS_CORE -DHAVE_STDINT_H -DHAVE_INTTYPES_H -D__STDC_FORMAT_MACROS -DPRId64=\"lld\" -DPRIu64=\"llu\" -DPRIuPTR=\"lu\"
INCFLAGS := -I$(SRC_DIR) \
            -I$(CORE_DIR) \
            -I$(CORE_DIR)/src \
            -I$(CORE_DIR)/stubs \
            -I$(CORE_DIR)/src/emucore \
            -I$(CORE_DIR)/src/common \
            -I$(CORE_DIR)/src/gui \
            -I$(SRC_DIR)/libretro-common/include \
            -I$(RETRO_DIR)

CFLAGS   := $(ARCH_FLAGS) $(OPT_FLAGS) $(WARN_FLAGS) $(DEFINES) $(INCFLAGS) -std=gnu11
CXXFLAGS := $(ARCH_FLAGS) $(OPT_FLAGS) $(WARN_FLAGS) $(DEFINES) $(INCFLAGS) -std=gnu++11 -fno-exceptions -fno-rtti

include $(SRC_DIR)/Makefile.common

# Override libretro-common INCFLAGS relative paths set by Makefile.common.
ALL_INC := $(INCFLAGS)

CFLAGS   := $(ARCH_FLAGS) $(OPT_FLAGS) $(WARN_FLAGS) $(DEFINES) $(ALL_INC) -std=gnu11
CXXFLAGS := $(ARCH_FLAGS) $(OPT_FLAGS) $(WARN_FLAGS) $(DEFINES) $(ALL_INC) -std=gnu++11 -fexceptions -fno-rtti

SOURCES_C := $(filter-out %vfs_implementation.c,$(SOURCES_C))
OBJS_CXX := $(patsubst $(SRC_DIR)/%.cxx,$(BUILD_DIR)/%.o,$(SOURCES_CXX))
OBJS_C   := $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/%.o,$(SOURCES_C))
SHIM_OBJ := $(BUILD_DIR)/core_shim.o $(BUILD_DIR)/vfs_shim.o
ALL_OBJS := $(SHIM_OBJ) $(OBJS_CXX) $(OBJS_C)

GCC_LIBDIR := $(shell $(CC) $(ARCH_FLAGS) -print-file-name=.)
LIBSTDCXX  := $(shell $(CXX) $(ARCH_FLAGS) -print-file-name=libstdc++.a)
LIBGCC     := $(shell $(CC) $(ARCH_FLAGS) -print-file-name=libgcc.a)
LIBM       := $(STDLIB_DIR)/lib/libm.a
LIBC       := $(STDLIB_DIR)/lib/libc.a

.PHONY: all clean

all: $(OUTPUT)

$(BUILD_DIR)/core_shim.o: $(RETRO_DIR)/core_shim.c
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) $(OPT_FLAGS) -fno-builtin -fno-tree-loop-distribute-patterns -I$(RETRO_DIR) -std=gnu11 -c -o $@ $<

$(BUILD_DIR)/vfs_shim.o: $(RETRO_DIR)/vfs_shim.c
	@mkdir -p $(dir $@)
	$(CC) $(ARCH_FLAGS) $(OPT_FLAGS) -I$(RETRO_DIR) -std=gnu11 -c -o $@ $<

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.cxx
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(OUTPUT): $(ALL_OBJS) $(RETRO_DIR)/core.ld
	@mkdir -p $(dir $@)
	$(CXX) $(ARCH_FLAGS) -nostdlib -nostartfiles -Wl,-T,$(RETRO_DIR)/core.ld -Wl,--emit-relocs -Wl,--gc-sections -o $@ $(ALL_OBJS) -Wl,--start-group $(LIBSTDCXX) $(LIBM) $(LIBC) $(LIBGCC) -Wl,--end-group
	@ls -lh $@

clean:
	rm -rf $(BUILD_DIR) $(OUTPUT)
