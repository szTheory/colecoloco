# ColecoLoco libretro core build.
# SPDX-License-Identifier: Apache-2.0

CC ?= cc
CFLAGS ?= -O2 -fPIC -std=c11 -Wall -Wextra -I../include -I../third_party/chips -I.
SRC := libretro.c ../src/core.c ../src/cpu_bus.c ../src/vdp.c ../src/input.c ../src/psg.c ../src/state.c
CORE_SRC := ../src/core.c ../src/cpu_bus.c ../src/vdp.c ../src/input.c ../src/psg.c ../src/state.c
# A MinGW-w64 compiler builds for Windows, native or cross. GCC reports
# *-mingw32 and LLVM MinGW reports *-windows-gnu.
ifneq ($(filter %mingw32 %windows-gnu,$(shell $(CC) -dumpmachine)),)
MINGW := 1
EXE := .exe
TARGET := colecoloco_libretro.dll
else
EXE :=
TARGET := colecoloco_libretro.so
endif
TEST := test_adapter$(EXE)
TEST_INPUT := test_adapter_input$(EXE)
TEST_DIAGNOSTICS := test_adapter_diagnostics$(EXE)
TEST_STATE := test_adapter_state$(EXE)
TEST_MEGACART := test_adapter_megacart$(EXE)
PROBE := colecoloco_probe$(EXE)
# Prefix for the test programs, such as RUN=wine for a cross build.
RUN ?=
SHIM := shim.inc
FIXTURE_DIR := build-fixtures
STATE_DEFS := -Dmalloc=adapter_test_malloc -Dfree=adapter_test_free -Dcalloc=adapter_test_calloc -Drealloc=adapter_test_realloc

UNAME_S := $(shell uname -s)
ifdef MINGW
LDFLAGS ?= -shared -static-libgcc
else ifeq ($(UNAME_S),Darwin)
LDFLAGS ?= -dynamiclib -undefined dynamic_lookup
else
LDFLAGS ?= -shared
endif

# Extra link flags for the probe only (the release package passes -static).
PROBE_LDFLAGS ?=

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

$(TEST_DIAGNOSTICS): $(SRC) test_adapter_diagnostics.c libretro.h ../include/colecoloco.h $(SHIM)
	$(CC) $(CFLAGS) $(SRC) test_adapter_diagnostics.c -o $@

$(TEST_STATE): $(SRC) test_adapter_state.c libretro.h ../include/colecoloco.h $(SHIM)
	$(CC) $(CFLAGS) $(STATE_DEFS) $(SRC) test_adapter_state.c -o $@

$(TEST_MEGACART): $(SRC) test_adapter_megacart.c libretro.h ../include/colecoloco.h $(SHIM)
	$(CC) $(CFLAGS) $(SRC) test_adapter_megacart.c -o $@

$(PROBE): $(CORE_SRC) colecoloco_probe.c ../include/colecoloco.h $(SHIM)
	$(CC) $(CFLAGS) $(CORE_SRC) colecoloco_probe.c -o $@ $(PROBE_LDFLAGS)

probe: $(PROBE)

test: $(TEST) $(TEST_INPUT) $(TEST_DIAGNOSTICS) $(TEST_STATE) $(TEST_MEGACART)
	$(RUN) ./$(TEST) $(FIXTURE_DIR) $(FIXTURE_DIR)/gem-grid.bin
	$(RUN) ./$(TEST_INPUT) $(FIXTURE_DIR) $(FIXTURE_DIR)/adapter-input.bin
	$(RUN) ./$(TEST_DIAGNOSTICS) $(FIXTURE_DIR)
	$(RUN) ./$(TEST_STATE) $(FIXTURE_DIR) $(FIXTURE_DIR)/gem-grid.bin $(FIXTURE_DIR)/adapter-input.bin
	$(RUN) ./$(TEST_MEGACART) $(FIXTURE_DIR)

clean:
	rm -f $(TARGET) $(TEST) $(TEST_INPUT) $(TEST_DIAGNOSTICS) $(TEST_STATE) $(TEST_MEGACART) $(PROBE) $(SHIM)
	rm -rf $(FIXTURE_DIR)

.PHONY: all clean test probe
