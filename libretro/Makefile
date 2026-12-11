# ColecoLoco libretro core build.
# SPDX-License-Identifier: Apache-2.0

CC ?= cc
CFLAGS ?= -O2 -fPIC -std=c11 -Wall -Wextra -I../include -I../third_party/chips -I.
SRC := libretro.c ../src/core.c ../src/cpu_bus.c ../src/vdp.c ../src/input.c ../src/psg.c
TARGET := colecoloco_libretro.so
TEST := test_adapter
TEST_INPUT := test_adapter_input
SHIM := shim.inc
FIXTURE_DIR := build-fixtures

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
LDFLAGS ?= -dynamiclib -undefined dynamic_lookup
else
LDFLAGS ?= -shared
endif

all: $(TARGET)

$(SHIM): ../fixtures/emit.py
	mkdir -p $(FIXTURE_DIR)
	python3 ../fixtures/emit.py --out-dir $(FIXTURE_DIR) --include $(SHIM)

$(TARGET): $(SRC) libretro.h ../include/colecoloco.h $(SHIM)
	$(CC) $(CFLAGS) $(SRC) -o $@ $(LDFLAGS)

$(TEST): $(SRC) test_adapter.c libretro.h ../include/colecoloco.h $(SHIM)
	$(CC) $(CFLAGS) $(SRC) test_adapter.c -o $@

$(TEST_INPUT): $(SRC) test_adapter_input.c libretro.h ../include/colecoloco.h $(SHIM)
	$(CC) $(CFLAGS) $(SRC) test_adapter_input.c -o $@

test: $(TEST) $(TEST_INPUT)
	./$(TEST) $(FIXTURE_DIR) $(FIXTURE_DIR)/gem-grid.bin
	./$(TEST_INPUT) $(FIXTURE_DIR) $(FIXTURE_DIR)/adapter-input.bin

clean:
	rm -f $(TARGET) $(TEST) $(TEST_INPUT) $(SHIM)
	rm -rf $(FIXTURE_DIR)

.PHONY: all clean test
