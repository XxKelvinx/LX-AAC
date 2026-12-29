# SPDX-License-Identifier: MIT
# LX-AAC with GNU make and GCC or Clang.
#   make                 program and static library in build/
#   make test            self test
#   make install         to PREFIX (default /usr/local)
#   make C_ONLY=1        plain C, no SIMD variants
VERSION := 1.0.0
ifeq ($(origin CC),default)
CC      := gcc
endif
AR      ?= ar
CFLAGS  ?= -O3
PREFIX  ?= /usr/local
BUILD   ?= build
FLAGS   := -std=c11 -Wall -Wextra -fno-math-errno -fno-trapping-math -fPIC -fvisibility=hidden -Iinclude
ifeq ($(OS),Windows_NT)
EXE     := .exe
LIBS    := -lshell32
LDFLAGS ?= -static
FLAGS   := $(filter-out -fPIC,$(FLAGS))
else
LIBS    := -lm -pthread
FLAGS   += -pthread
endif

ARCH    := $(shell $(CC) -dumpmachine)
CORES   := c
ifndef C_ONLY
ifneq (,$(findstring x86_64,$(ARCH))$(findstring amd64,$(ARCH))$(findstring i686,$(ARCH))$(findstring i386,$(ARCH)))
CORES   += sse2 avx2
endif
ifneq (,$(findstring aarch64,$(ARCH))$(findstring arm64,$(ARCH)))
CORES   += neon
endif
else
FLAGS   += -DLXAAC_C_ONLY
endif

LIB_OBJ := $(BUILD)/lxaac.o $(BUILD)/threads.o $(CORES:%=$(BUILD)/core_%.o)
CLI_OBJ := $(BUILD)/cli_main.o $(BUILD)/cli_input.o $(BUILD)/cli_flac.o $(BUILD)/cli_m4a.o

all: $(BUILD)/lxaac$(EXE) $(BUILD)/liblxaac.a

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/core_sse2.o: FLAGS += -msse2
$(BUILD)/core_avx2.o: FLAGS += -mavx2 -mfma -mbmi -mbmi2

$(BUILD)/%.o: src/%.c $(wildcard src/*.h src/core/*) include/lxaac.h | $(BUILD)
	$(CC) $(FLAGS) $(CFLAGS) -c $< -o $@
$(BUILD)/cli_%.o: cli/%.c cli/cli.h include/lxaac.h src/threads.h | $(BUILD)
	$(CC) $(FLAGS) $(CFLAGS) -c $< -o $@

$(BUILD)/liblxaac.a: $(LIB_OBJ)
	rm -f $@
	$(AR) rcs $@ $^
$(BUILD)/lxaac$(EXE): $(CLI_OBJ) $(BUILD)/liblxaac.a
	$(CC) $(LDFLAGS) $^ -o $@ $(LIBS)
$(BUILD)/selftest$(EXE): tests/selftest.c $(BUILD)/liblxaac.a
	$(CC) $(FLAGS) $(CFLAGS) $(LDFLAGS) $^ -o $@ $(LIBS)

test: $(BUILD)/selftest$(EXE)
	$(BUILD)/selftest$(EXE)

$(BUILD)/lxaac.pc: lxaac.pc.in | $(BUILD)
	sed -e 's|@PREFIX@|$(PREFIX)|' -e 's|@VERSION@|$(VERSION)|' $< > $@

install: all $(BUILD)/lxaac.pc
	mkdir -p $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/lib/pkgconfig $(DESTDIR)$(PREFIX)/include
	cp $(BUILD)/lxaac$(EXE) $(DESTDIR)$(PREFIX)/bin/
	cp $(BUILD)/liblxaac.a $(DESTDIR)$(PREFIX)/lib/
	cp $(BUILD)/lxaac.pc $(DESTDIR)$(PREFIX)/lib/pkgconfig/
	cp include/lxaac.h $(DESTDIR)$(PREFIX)/include/

clean:
	rm -rf $(BUILD)

.PHONY: all test install clean
