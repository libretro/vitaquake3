STATIC_LINKING := 0
AR             := ar

ifneq ($(V),1)
   Q := @
endif

ifneq ($(SANITIZER),)
   CFLAGS   := -fsanitize=$(SANITIZER) $(CFLAGS)
   CXXFLAGS := -fsanitize=$(SANITIZER) $(CXXFLAGS)
   LDFLAGS  := -fsanitize=$(SANITIZER) $(LDFLAGS)
endif

ifeq ($(platform),)
platform = unix
ifeq ($(shell uname -a),)
   platform = win
else ifneq ($(findstring MINGW,$(shell uname -a)),)
   platform = win
else ifneq ($(findstring Darwin,$(shell uname -a)),)
   platform = osx
else ifneq ($(findstring win,$(shell uname -a)),)
   platform = win
endif
endif

# system platform
system_platform = unix
ifeq ($(shell uname -a),)
	EXE_EXT = .exe
	system_platform = win
else ifneq ($(findstring Darwin,$(shell uname -a)),)
	system_platform = osx
	arch = intel
ifeq ($(shell uname -p),arm)
	arch = arm
endif
ifeq ($(shell uname -p),powerpc)
	arch = ppc
endif
else ifneq ($(findstring MINGW,$(shell uname -a)),)
	system_platform = win
endif

CORE_DIR    += .
TARGET_NAME := vitaquake3
LIBM		    = -lm

ifeq ($(STATIC_LINKING), 1)
EXT := a
endif

ifeq ($(platform), unix)
	EXT ?= so
   TARGET := $(TARGET_NAME)_libretro.$(EXT)
   fpic := -fPIC
   ifneq ($(findstring SunOS,$(shell uname -a)),)
      SHARED := -shared -z defs
   else
      SHARED := -shared -Wl,--version-script=$(CORE_DIR)/link.T -Wl,--no-undefined
   endif
   LDFLAGS += -lGL
   HAVE_VULKAN ?= 1
else ifeq ($(platform), webos)
   # LG webOS: Linux with OpenGL ES only, so the OpenGL ES renderer
   # (Makefile.common) and no libGL to link.
   EXT ?= so
   TARGET := $(TARGET_NAME)_libretro.$(EXT)
   fpic := -fPIC
   SHARED := -shared -Wl,--version-script=$(CORE_DIR)/link.T -Wl,--no-undefined
   HAVE_GLES = 1
else ifeq ($(platform), linux-portable)
   TARGET := $(TARGET_NAME)_libretro.$(EXT)
   fpic := -fPIC -nostdlib
   SHARED := -shared -Wl,--version-script=$(CORE_DIR)/link.T
	LIBM :=
else ifneq (,$(findstring osx,$(platform)))
   TARGET := $(TARGET_NAME)_libretro.dylib
   fpic := -fPIC
   SHARED := -dynamiclib
   LDFLAGS += -framework OpenGL
   HAVE_VULKAN ?= 1
   HAVE_METAL ?= 1

   ifeq ($(CROSS_COMPILE),1)
		TARGET_RULE   = -target $(LIBRETRO_APPLE_PLATFORM) -isysroot $(LIBRETRO_APPLE_ISYSROOT)
		CFLAGS   += $(TARGET_RULE)
		CPPFLAGS += $(TARGET_RULE)
		CXXFLAGS += $(TARGET_RULE)
		LDFLAGS  += $(TARGET_RULE)
   endif

ifeq ($(UNIVERSAL),1)
ifeq ($(ARCHFLAGS),)
   ARCHFLAGS = -arch i386 -arch x86_64
ifeq ($(archs),arm)
   ARCHFLAGS = -arch arm64
endif
ifeq ($(archs),ppc)
   ARCHFLAGS = -arch ppc -arch ppc64
endif
endif

   CXXFLAGS += $(ARCHFLAGS)
   LFLAGS += $(ARCHFLAGS)
endif


# iOS (ios-arm64, ios9: ARMv7) and tvOS (tvos-arm64): OpenGL ES only, so the
# OpenGL ES renderer (Makefile.common). Its functions come from the frontend:
# no GL framework is linked. An app may not make memory executable there, so the
# QVMs are interpreted (vm_local.h).
else ifneq (,$(findstring ios,$(platform)))
   TARGET := $(TARGET_NAME)_libretro_ios.dylib
   fpic := -fPIC
   SHARED := -dynamiclib -framework CoreFoundation
   HAVE_GLES = 1
   COREDEFINES += -DNO_VM_COMPILED
ifeq ($(IOSSDK),)
   IOSSDK := $(shell xcodebuild -version -sdk iphoneos Path)
endif
ifeq ($(platform),ios-arm64)
   APPLE_ARCH := arm64
   # (the 64-bit devices have Metal)
   HAVE_METAL ?= 1
else
   APPLE_ARCH := armv7
endif
   CC = clang -arch $(APPLE_ARCH) -isysroot $(IOSSDK) -miphoneos-version-min=8.0
else ifeq ($(platform), tvos-arm64)
   TARGET := $(TARGET_NAME)_libretro_tvos.dylib
   fpic := -fPIC
   SHARED := -dynamiclib -framework CoreFoundation
   HAVE_GLES = 1
   HAVE_METAL ?= 1
   COREDEFINES += -DNO_VM_COMPILED
ifeq ($(IOSSDK),)
   IOSSDK := $(shell xcodebuild -version -sdk appletvos Path)
endif
   APPLE_ARCH := arm64
   CC = clang -arch $(APPLE_ARCH) -isysroot $(IOSSDK) -mappletvos-version-min=11.0
else ifneq (,$(findstring qnx,$(platform)))
	TARGET := $(TARGET_NAME)_libretro_qnx.so
   fpic := -fPIC
   SHARED := -shared -Wl,--version-script=$(CORE_DIR)/link.T -Wl,--no-undefined
else ifeq ($(platform), emscripten)
   TARGET := $(TARGET_NAME)_libretro_emscripten.bc
   fpic := -fPIC
   SHARED := -shared -Wl,--version-script=$(CORE_DIR)/link.T -Wl,--no-undefined
else ifeq ($(platform), vita)
   TARGET := $(TARGET_NAME)_vita.a
   CC = arm-vita-eabi-gcc
   AR = arm-vita-eabi-ar
   CXXFLAGS += -Wl,-q -Wall -O3
   STATIC_LINKING = 1
# Nintendo Switch (libnx)
else ifeq ($(platform), libnx)
    include $(DEVKITPRO)/libnx/switch_rules
    EXT=a
    TARGET := $(TARGET_NAME)_libretro_$(platform).$(EXT)
    DEFINES := -DSWITCH=1 -D__SWITCH__=1 -fcommon -DHAVE_LIBNX=1 -D_DEFAULT_SOURCE -DVMJIT_LIBNX
    CFLAGS	:= $(INCDIRS) $(DEFINES) -g -fPIE -I$(LIBNX)/include/ -I$(PORTLIBS)/include/ -ffunction-sections -fdata-sections -ftls-model=local-exec
    CFLAGS += -fvisibility=hidden
    CFLAGS	+= -march=armv8-a -mtune=cortex-a57 -mtp=soft -mcpu=cortex-a57+crc+fp+simd
    CXXFLAGS := $(ASFLAGS) $(CFLAGS) -std=gnu++11
    STATIC_LINKING = 1
    # The deko3d renderer calls the library of a RetroArch built with
    # HAVE_DEKO3D=1, by weak references: with another RetroArch, the core
    # draws with OpenGL.
    HAVE_DEKO3D ?= 1
# Nintendo Switch 2 (libounce)
else ifeq ($(platform), libounce)
   include $(DEVKITPRO)/libounce/switch2_rules
   TARGET := $(TARGET_NAME)_libretro_$(platform).elf
   TARGET_NRO := $(TARGET:.elf=.nro)

   fpic := -fPIC
   SHARED := -shared -Wl,--version-script=$(CORE_DIR)/link.T -Wl,--no-undefined

   CFLAGS += $(CPPFLAGS) -DSWITCH=1 -fcommon -DHAVE_LIBNX=1 -D_DEFAULT_SOURCE
   CFLAGS += -O3 -fomit-frame-pointer
   CFLAGS += -ffunction-sections -fdata-sections
   CFLAGS += -I$(LIBNX)/include/

   LDFLAGS += -Wl,-soname,$(TARGET_NRO)
   HAVE_GLES = 1
   # drako3d, deko3d for this console, is RetroArch's too
   CFLAGS += -D__SWITCH2__
   HAVE_DEKO3D ?= $(if $(wildcard $(LIBNX)/include/drako3d.h),1,0)
else
   CC ?= gcc
   TARGET := $(TARGET_NAME)_libretro.dll
   SHARED := -shared -static-libgcc -static-libstdc++ -s -Wl,--version-script=$(CORE_DIR)/link.T -Wl,--no-undefined
   LDFLAGS += -lwsock32 -lws2_32 -lopengl32
   HAVE_VULKAN ?= 1
   HAVE_D3D9 ?= 1
   HAVE_D3D11 ?= 1
   HAVE_D3D12 ?= 1
endif

LDFLAGS += $(LIBM)

# The Metal renderer sends its messages through the Objective-C runtime, and
# links nothing else of Apple's. On the tests' stand-in for it (METAL_HEADERS)
# the program that loads the core has that.
comma := ,
ifeq ($(HAVE_METAL), 1)
ifneq ($(METAL_HEADERS),)
   SHARED := $(filter-out -Wl$(comma)--no-undefined,$(SHARED))
else
   LDFLAGS += -lobjc
endif
endif

ifeq ($(DEBUG), 1)
   CFLAGS += -O0 -g -DDEBUG
   CXXFLAGS += -O0 -g -DDEBUG
else
   CFLAGS += -O3 -DRELEASE
   CXXFLAGS += -O3
endif

include Makefile.common

OBJECTS := $(SOURCES_C:.c=.o) $(SOURCES_WOLF:.c=.wolf.o) $(SOURCES_HWR:.c=.hwr.o) $(SOURCES_HWR_WOLF:.c=.hwrwolf.o)

COMPILE_PLATFORM=$(shell uname | sed -e 's/_.*//' | tr '[:upper:]' '[:lower:]' | sed -e 's/\//_/g')
COMPILE_ARCH=$(shell uname -m | sed -e 's/i.86/x86/' | sed -e 's/^arm.*/arm/')
# Cross-compiled: the build host's machine is not the target's
ifeq ($(WEBOS_ARCH), armv7a)
  COMPILE_ARCH=arm
else ifeq ($(WEBOS_ARCH), aarch64)
  COMPILE_ARCH=aarch64
endif

ifeq ($(COMPILE_PLATFORM),cygwin)
  PLATFORM=mingw32
endif

ifndef PLATFORM
PLATFORM=$(COMPILE_PLATFORM)
endif
export PLATFORM

ifeq ($(PLATFORM),mingw32)
  MINGW=1
endif
ifeq ($(PLATFORM),mingw64)
  MINGW=1
endif

ifeq ($(COMPILE_ARCH),i86pc)
  COMPILE_ARCH=x86
endif

ifeq ($(COMPILE_ARCH),amd64)
  COMPILE_ARCH=x86_64
endif
ifeq ($(COMPILE_ARCH),x64)
  COMPILE_ARCH=x86_64
endif

ifeq ($(COMPILE_ARCH),powerpc)
  COMPILE_ARCH=ppc
endif
ifeq ($(COMPILE_ARCH),powerpc64)
  COMPILE_ARCH=ppc64
endif

ifeq ($(COMPILE_ARCH),axp)
  COMPILE_ARCH=alpha
endif
ifneq (,$(filter libnx libounce ios-arm64 tvos-arm64,$(platform)))
  COMPILE_ARCH=aarch64
else ifneq (,$(findstring ios,$(platform)))
  COMPILE_ARCH=arm
endif

# The VM interpreter reads its int stack as floats
CFLAGS   += -fno-strict-aliasing
CFLAGS   += -Wall -fno-math-errno -D__LIBRETRO__ $(fpic) -DARCH_STRING=\"$(COMPILE_ARCH)\" -DBOTLIB -DPRODUCT_VERSION=\"1.36_GIT_ba68b99c-2018-01-23\"
CXXFLAGS += -Wall -D__LIBRETRO__ $(fpic) -fpermissive -fno-rtti -fno-exceptions -std=gnu++11

ifneq (,$(filter unix webos,$(platform)))
CFLAGS += -std=gnu99
else
CFLAGS += -std=c99
endif
CFLAGS     += $(INCFLAGS) $(COREDEFINES)
CXXFLAGS   += $(INCFLAGS)

all: $(TARGET)

ifeq ($(platform), libounce)
all: $(TARGET_NRO)
endif

$(TARGET): $(OBJECTS)
ifeq ($(STATIC_LINKING), 1)
	$(AR) rcs $@ $(OBJECTS)
else
	$(CC) $(fpic) $(SHARED) -o $@ $(OBJECTS) $(LDFLAGS)
endif

# Every object is older than none of the headers: one that kept its old layout
# of a struct that a header changed would crash. Which file includes which is
# not worked out, so a changed header rebuilds everything. The rule itself is
# the one that devkitPro's rules have too, and takes its place.
headers_in = $(foreach d,$(wildcard $(1)/*),$(call headers_in,$(d)) $(filter %.h,$(d)))
HEADERS := $(call headers_in,$(CORE_DIR)/code)

$(OBJECTS): $(HEADERS) $(CORE_DIR)/Makefile $(CORE_DIR)/Makefile.common

%.wolf.o: %.c
	$(CC) $(WOLFDEFINES) $(CFLAGS) $(fpic) -c -o $@ $<

%.hwr.o: %.c
	$(CC) $(HWRINCLUDES) $(CFLAGS) $(HWRDEFINES) $(fpic) -c -o $@ $<

%.hwrwolf.o: %.c
	$(CC) $(HWRINCLUDES) $(WOLFDEFINES) $(CFLAGS) $(HWRDEFINES) $(fpic) -c -o $@ $<

%.o: %.c
	$(CC) $(CFLAGS) $(fpic) -c -o $@ $<

clean:
	rm -f $(OBJECTS) $(TARGET) $(TARGET_NRO)

.PHONY: clean

print-%:
	@echo '$*=$($*)'
