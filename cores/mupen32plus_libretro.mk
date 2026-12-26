# Build mupen32plus_libretro.so for Linux x86_64 RetroArch
# Uses ConsoleOS's n32_soft_rdp.c software RDP with parallel-n64's RSP HLE emitters.

ROOT_DIR    := ../../parallel-n64
BUILD_DIR   := build/mupen32plus_libretro
OUTPUT      := build/mupen32plus_libretro.so

CC  := gcc
CXX := g++

OPT_FLAGS  := -O3 -DNDEBUG -fPIC -fno-strict-aliasing
WARN_FLAGS := -Wall -Wno-sign-compare -Wno-unused-variable -Wno-unused-function -Wno-unused-parameter -Wno-uninitialized -Wno-overflow -Wno-format -Wno-missing-braces -Wno-implicit-fallthrough -Wno-incompatible-pointer-types -Wno-nonnull

HAVE_OPENGL     := 0
HAVE_OPENGLES   := 0
HAVE_OPENGLES2  := 0
HAVE_OPENGLES3  := 0
HAVE_PARALLEL   := 0
HAVE_GLIDEN64   := 0
HAVE_THR_AL     := 1
HAVE_RDP_DUMP   := 0
HAVE_NEON       := 0
WITH_DYNAREC    :=
STATIC_LINKING  := 0
ENABLE_64BIT_HACKS := 0

include $(ROOT_DIR)/Makefile.common

SOURCES_C   := $(filter-out %mupen64plus-video-angrylion/n64video.c,$(SOURCES_C))
SOURCES_C   := $(sort $(SOURCES_C))
SOURCES_CXX := $(sort $(SOURCES_CXX))
SOURCES_ASM := $(sort $(SOURCES_ASM))

DEFINES := -D__LIBRETRO__ -DMUPEN32_SOFT_RDP -DNO_OPENGL \
           -DNO_ASM -DM64P_COMPONENT_API=1 \
           -DHAVE_THR_AL -DFRONTEND_SUPPORTS_RGB565 \
           -DHAVE_STDINT_H -DHAVE_INTTYPES_H -D__STDC_FORMAT_MACROS \
           -D_GNU_SOURCE -DPARALLEL_N64_VERSION=\"mupen32plus\" \
           -DHAVE_THREADS

COMMON_FLAGS := $(OPT_FLAGS) $(WARN_FLAGS) $(DEFINES) $(INCFLAGS)
CFLAGS   := $(COMMON_FLAGS) -std=gnu11
CXXFLAGS := $(COMMON_FLAGS) -std=gnu++11 -fno-exceptions -fno-rtti
ASFLAGS  := $(OPT_FLAGS) $(DEFINES) $(INCFLAGS)

OBJS_C   := $(patsubst $(ROOT_DIR)/%.c,$(BUILD_DIR)/%.o,$(SOURCES_C))
OBJS_CXX := $(patsubst $(ROOT_DIR)/%.cpp,$(BUILD_DIR)/%.o,$(SOURCES_CXX))
OBJS_ASM := $(patsubst $(ROOT_DIR)/%.S,$(BUILD_DIR)/%.o,$(SOURCES_ASM))
LOCAL_OBJ := $(BUILD_DIR)/n32_soft_rdp.o $(BUILD_DIR)/n32_soft_host_stubs.o
ALL_OBJS := $(LOCAL_OBJ) $(OBJS_C) $(OBJS_CXX) $(OBJS_ASM)

.PHONY: all clean

all: $(OUTPUT)

$(BUILD_DIR)/n32_soft_rdp.o: n32_soft_rdp.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/n32_soft_host_stubs.o: n32_soft_host_stubs.c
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

$(OUTPUT): $(ALL_OBJS)
	@mkdir -p $(dir $@)
	$(CXX) -shared -fPIC -Wl,--no-undefined -o $@ $(ALL_OBJS) -lm -lpthread -ldl
	@ls -lh $@

clean:
	rm -rf $(BUILD_DIR) $(OUTPUT)
