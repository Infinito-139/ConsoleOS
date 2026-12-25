CIRCLE_STDLIB_HOME ?= ../../circle-stdlib
include $(CIRCLE_STDLIB_HOME)/Config.mk

GC_SECTIONS = 1
DEFINE += -DCONSOLEOS_USE_STDLIB

OBJS = main.o \
       kernel.o \
       configmanager.o \
       metadata/gamedb.o \
       metadata/gamedb_data.o \
       input/inputmanager.o \
       menu/menumanager.o \
       audio/audiomanager.o \
       video/png_loader.o \
       video/ui_font_data.o \
       video/video_worker.o \
       retro/core_loader.o \
       retro/system_registry.o \
       retro/retro_host.o \
       retro/test_core.o \
       inflate.o \
       zipreader.o

LIBS = $(CIRCLEHOME)/lib/sound/libsound.a \
       $(CIRCLE_STDLIB_LIBS)

ifeq ($(SELFTEST),1)
DEFINE += -DARCADEOS_SELFTEST
endif

include $(CIRCLEHOME)/Rules.mk

INCLUDE := $(CIRCLE_STDLIB_INCLUDES) $(INCLUDE)

-include $(DEPS)
