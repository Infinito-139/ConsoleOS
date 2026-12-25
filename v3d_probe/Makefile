CIRCLE_STDLIB_HOME ?= ../../circle-stdlib
include $(CIRCLE_STDLIB_HOME)/Config.mk

GC_SECTIONS = 1
DEFINE += -DCONSOLEOS_USE_STDLIB

OBJS = main.o kernel.o

LIBS = $(CIRCLE_STDLIB_LIBS)

include $(CIRCLEHOME)/Rules.mk

INCLUDE := $(CIRCLE_STDLIB_INCLUDES) $(INCLUDE)

-include $(DEPS)
