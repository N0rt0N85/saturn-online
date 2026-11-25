# Squares, built with Jo Engine (https://github.com/johannes-fetz/joengine).
# JOENGINE is Jo Engine's folder: compile.bat and compile.sh pass it, or run make JOENGINE=/path/to/joengine
JOENGINE ?= ../../../joengine

JO_COMPILE_WITH_VIDEO_MODULE = 0
JO_COMPILE_WITH_BACKUP_MODULE = 0
JO_COMPILE_WITH_TGA_MODULE = 0
JO_COMPILE_WITH_AUDIO_MODULE = 0
JO_COMPILE_WITH_3D_MODULE = 0
JO_COMPILE_WITH_PSEUDO_MODE7_MODULE = 0
JO_COMPILE_WITH_EFFECTS_MODULE = 0
JO_COMPILE_WITH_FS_MODULE = 0
JO_COMPILE_WITH_DUAL_CPU_MODULE = 0
JO_GLOBAL_MEMORY_SIZE_FOR_MALLOC = 262144
JO_DEBUG = 0
JO_COMPILE_USING_SGL = 1

SRCS = main.c ../netlink.c ../netplay.c ../nlpipe.c ../nlserial.c ../nlusb.c
CCFLAGS += $(EXAMPLE_DEFS)
JO_ENGINE_SRC_DIR = $(JOENGINE)/jo_engine
COMPILER_DIR = $(JOENGINE)/Compiler
include $(COMPILER_DIR)/COMMON/jo_engine_makefile
