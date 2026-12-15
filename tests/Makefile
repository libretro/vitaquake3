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

INCLUDES := -I$(CORE_DIR)/code/renderergl1 -I$(CORE_DIR)/code/renderercommon \
	-I$(CORE_DIR)/code/qcommon -I$(CORE_DIR)/code/client -I$(CORE_DIR)/code/libretro \
	-I$(CORE_DIR)/code/libretro-common/include -I$(CORE_DIR)/code/sys
TEST_CFLAGS := -O2 -g -Wall -D__LIBRETRO__ -DARCH_STRING=\"$(shell uname -m)\" -DNO_VM_COMPILED -DBOTLIB -DUSE_INTERNAL_JPEG \
	-std=gnu99 $(INCLUDES) $(SANITIZE)

all: run

core:
	$(MAKE) -C $(CORE_DIR) SANITIZER=$(SANITIZER)

gl1_draw_test: gl1_draw_test.c core
	$(CC) $(TEST_CFLAGS) -c gl1_draw_test.c -o gl1_draw_test.o
	$(CC) $(SANITIZE) -o $@ gl1_draw_test.o \
		$$(find $(CORE_DIR)/code -name '*.o' | grep -v 'renderergl2\|renderercommon_gl2\|glimp_gl2') \
		-lGL -lm -lpthread -ldl

run: gl1_draw_test
	./gl1_draw_test
	sh ./no_glfinish.sh $(CORE_DIR)

clean:
	rm -f gl1_draw_test gl1_draw_test.o

.PHONY: all core run clean
