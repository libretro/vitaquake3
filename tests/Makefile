# Regression tests. Builds the core's GL1 objects, then links each test
# against them with a mock GL. Needs the default (GL1) build of the core:
# run make clean in the core first if it was last built with RENDERER_GL2.
#   make -C tests                                  build and run
#   make -C tests SANITIZER=address,undefined      same, sanitized
CORE_DIR := ..
CC ?= cc
ifneq ($(SANITIZER),)
   SANITIZE := -fsanitize=$(SANITIZER) -fno-omit-frame-pointer
endif

comma := ,
INCLUDES := -I$(CORE_DIR)/code/renderergl1 -I$(CORE_DIR)/code/renderercommon \
	-I$(CORE_DIR)/code/qcommon -I$(CORE_DIR)/code/client -I$(CORE_DIR)/code/libretro \
	-I$(CORE_DIR)/code/libretro-common/include -I$(CORE_DIR)/code/sys
TEST_CFLAGS := -O2 -g -Wall -D__LIBRETRO__ -DARCH_STRING=\"$(shell uname -m)\" -DNO_VM_COMPILED -DBOTLIB \
	-std=gnu99 $(INCLUDES) $(SANITIZE)

# vm_jit_test builds only the VM sources, with the compiler for this machine
VM_SOURCES := $(CORE_DIR)/code/qcommon/vm_interpreted.c $(CORE_DIR)/code/qcommon/vm_jit.c \
	$(CORE_DIR)/code/qcommon/vm_x86_64.c $(CORE_DIR)/code/qcommon/vm_aarch64.c \
	$(CORE_DIR)/code/qcommon/vm_armv7.c $(CORE_DIR)/code/qcommon/vm_x86.c
VM_CFLAGS := -O2 -g -Wall -fno-math-errno -DVM_LOOP_LIMIT=0x100000 -D__LIBRETRO__ -DARCH_STRING=\"$(shell uname -m)\" -DBOTLIB \
	-std=gnu99 -I$(CORE_DIR)/code/qcommon -I$(CORE_DIR)/code/libretro-common/include $(SANITIZE)

all: run

core:
	$(MAKE) -C $(CORE_DIR) SANITIZER=$(SANITIZER)

gl1_draw_test: gl1_draw_test.c core
	$(CC) $(TEST_CFLAGS) -c gl1_draw_test.c -o gl1_draw_test.o
	$(CC) $(SANITIZE) -o $@ gl1_draw_test.o \
		$$(find $(CORE_DIR)/code -name '*.o' | grep -v 'renderergl2\|renderercommon_gl2\|glimp_gl2') \
		-lGL -lm -lpthread -ldl

zone_state_test: zone_state_test.c core
	$(CC) $(TEST_CFLAGS) -c zone_state_test.c -o zone_state_test.o
	$(CC) $(SANITIZE) -o $@ zone_state_test.o \
		$$(find $(CORE_DIR)/code -name '*.o' | grep -v 'renderergl2\|renderercommon_gl2\|glimp_gl2') \
		-lGL -lm -lpthread -ldl

vm_call_test: vm_call_test.c core
	$(CC) $(TEST_CFLAGS) -c vm_call_test.c -o vm_call_test.o
	$(CC) $(SANITIZE) -o $@ vm_call_test.o \
		$$(find $(CORE_DIR)/code -name '*.o' | grep -v 'renderergl2\|renderercommon_gl2\|glimp_gl2') \
		-lGL -lm -lpthread -ldl

jpeg_test: jpeg_test.c core
	$(CC) $(TEST_CFLAGS) -c jpeg_test.c -o jpeg_test.o
	$(CC) $(SANITIZE) $(foreach f,FS_ReadFile FS_FreeFile FS_WriteFile Z_TagMalloc Z_TagMallocDebug Z_Free Hunk_AllocateTempMemory Hunk_FreeTempMemory \
		Com_RefPrintf Com_Error,-Wl$(comma)--wrap=$(f)) -o $@ jpeg_test.o \
		$$(find $(CORE_DIR)/code -name '*.o' | grep -v 'renderergl2\|renderercommon_gl2\|glimp_gl2') \
		-lGL -lm -lpthread -ldl

huffman_test: huffman_test.c core
	$(CC) $(TEST_CFLAGS) -c huffman_test.c -o huffman_test.o
	$(CC) $(SANITIZE) -o $@ huffman_test.o \
		$$(find $(CORE_DIR)/code -name '*.o' | grep -v 'renderergl2\|renderercommon_gl2\|glimp_gl2') \
		-lGL -lm -lpthread -ldl

vm_jit_test: vm_jit_test.c $(VM_SOURCES)
	$(CC) $(VM_CFLAGS) -o $@ vm_jit_test.c $(VM_SOURCES) -lm

snd_kernel_test: snd_kernel_test.c $(CORE_DIR)/code/client/snd_kernel.h
	$(CC) -O2 -g -Wall -std=gnu99 -I$(CORE_DIR)/code/libretro-common/include $(SANITIZE) -o $@ snd_kernel_test.c -lm

tr_kernel_test: tr_kernel_test.c $(CORE_DIR)/code/renderergl1/tr_kernel.h
	$(CC) -O2 -g -Wall -std=gnu99 -ffp-contract=off -I$(CORE_DIR)/code/libretro-common/include $(SANITIZE) -o $@ tr_kernel_test.c -lm

run: gl1_draw_test zone_state_test vm_call_test jpeg_test huffman_test vm_jit_test snd_kernel_test tr_kernel_test
	./snd_kernel_test
	./tr_kernel_test
	./gl1_draw_test
	./zone_state_test
	./vm_call_test
	./jpeg_test
	./huffman_test
	./vm_jit_test
	sh ./jpeg_sources.sh $(CORE_DIR)
	sh ./savestate_globals.sh $(CORE_DIR)
	sh ./no_glfinish.sh $(CORE_DIR)
	[ -n "$(SANITIZER)" ] || sh ./no_clock.sh $(CORE_DIR)/vitaquake3_libretro.so

clean:
	rm -f gl1_draw_test gl1_draw_test.o zone_state_test zone_state_test.o vm_call_test vm_call_test.o \
		jpeg_test jpeg_test.o huffman_test huffman_test.o vm_jit_test snd_kernel_test tr_kernel_test

.PHONY: all core run clean
