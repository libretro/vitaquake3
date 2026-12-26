LOCAL_PATH := $(call my-dir)

CORE_DIR := $(LOCAL_PATH)/..

# Android has OpenGL ES only, so the core is built with ioquake3's OpenGL 2
# renderer, which runs on OpenGL ES 2/3 (see Makefile.common).
HAVE_GLES := 1

include $(CORE_DIR)/Makefile.common

ifeq ($(TARGET_ARCH_ABI),arm64-v8a)
  COMPILE_ARCH := aarch64
else ifeq ($(TARGET_ARCH_ABI),armeabi-v7a)
  COMPILE_ARCH := arm
else ifeq ($(TARGET_ARCH_ABI),x86_64)
  COMPILE_ARCH := x86_64
else
  COMPILE_ARCH := x86
endif

COREFLAGS := -D__LIBRETRO__ -DANDROID -DARCH_STRING=\"$(COMPILE_ARCH)\" -DBOTLIB \
             -DPRODUCT_VERSION=\"1.36_GIT_ba68b99c-2018-01-23\" \
             $(COREDEFINES) $(INCFLAGS)

# Return to Castle Wolfenstein's bot library (Makefile.common), a file of which is
# Quake III's as well: ndk-build does not compile one twice within a module
include $(CLEAR_VARS)
LOCAL_MODULE    := retro_wolf
LOCAL_SRC_FILES := $(SOURCES_WOLF)
LOCAL_CFLAGS    := $(COREFLAGS) $(WOLFDEFINES) -std=gnu99 -fno-strict-aliasing
include $(BUILD_STATIC_LIBRARY)

include $(CLEAR_VARS)
LOCAL_MODULE    := retro
LOCAL_SRC_FILES := $(SOURCES_C)
LOCAL_CFLAGS    := $(COREFLAGS) -std=gnu99 -fno-strict-aliasing
LOCAL_LDFLAGS   := -Wl,-version-script=$(CORE_DIR)/link.T
LOCAL_LDLIBS    := -llog -lm
LOCAL_STATIC_LIBRARIES := retro_wolf
include $(BUILD_SHARED_LIBRARY)
