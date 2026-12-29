# SPDX-License-Identifier: GPL-2.0-only
CC      ?= gcc
HOSTCC  ?= gcc
CFLAGS  ?= -std=gnu11 -Wall -Wextra -Werror -Wformat-security -fstack-protector-strong -D_FORTIFY_SOURCE=2 -Os
LDFLAGS ?=
LDLIBS  := -lm

INC_FLAGS := -Isrc/include
ASAN_CFLAGS := -std=gnu11 -Wall -Wextra -Werror -Wformat-security -fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g -Isrc/include
ASAN_LDFLAGS := -fsanitize=address,undefined -lm

CORE_SRCS := $(wildcard src/core/*.c)
HAL_SRCS  := $(wildcard src/hal/*.c)
PROTO_SRCS := $(wildcard src/proto/*.c src/proto/*/*.c)

BUILD_DIR := build
TEST_DIR  := build-test

.PHONY: all test-asan clean

all: $(BUILD_DIR)/pond $(BUILD_DIR)/ponctl

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/pond: $(CORE_SRCS) $(HAL_SRCS) $(PROTO_SRCS) src/cmd/pond.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(INC_FLAGS) $^ -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD_DIR)/ponctl: src/core/buf.c src/core/datapath.c src/core/ipc.c src/core/pkt_sock.c $(HAL_SRCS) src/cmd/ponctl.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(INC_FLAGS) $^ -o $@ $(LDFLAGS) $(LDLIBS)

test-asan: $(TEST_DIR)/test_core_hal $(TEST_DIR)/test_proto
	./$(TEST_DIR)/test_core_hal
	./$(TEST_DIR)/test_proto

$(TEST_DIR):
	mkdir -p $(TEST_DIR)

$(TEST_DIR)/test_core_hal: $(CORE_SRCS) $(HAL_SRCS) tests/test_core_hal.c | $(TEST_DIR)
	$(HOSTCC) $(ASAN_CFLAGS) $^ -o $@ $(ASAN_LDFLAGS)

$(TEST_DIR)/test_proto: $(CORE_SRCS) $(HAL_SRCS) $(PROTO_SRCS) tests/test_proto.c | $(TEST_DIR)
	$(HOSTCC) $(ASAN_CFLAGS) $^ -o $@ $(ASAN_LDFLAGS)

clean:
	rm -rf $(BUILD_DIR) $(TEST_DIR)
