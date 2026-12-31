# SPDX-License-Identifier: GPL-2.0-only
CC      ?= gcc
HOSTCC  ?= gcc
CFLAGS  ?= -std=gnu11 -Wall -Wextra -Werror -Wformat-security -fstack-protector-strong -D_FORTIFY_SOURCE=2 -Os
LDFLAGS ?=

INC_FLAGS    := -Isrc
ASAN_CFLAGS  := -std=gnu11 -Wall -Wextra -Werror -Wformat-security -fsanitize=address,undefined -fno-omit-frame-pointer -O1 -g -Isrc
ASAN_LDFLAGS := -fsanitize=address,undefined

BUILD_DIR := build
TEST_DIR  := build-test

.PHONY: all test-asan clean

all: $(BUILD_DIR)/router-buttond

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/router-buttond: src/button_fsm.c src/sys_ops.c src/main.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(INC_FLAGS) $^ -o $@ $(LDFLAGS)

test-asan: $(TEST_DIR)/test_router_buttons
	./$(TEST_DIR)/test_router_buttons

$(TEST_DIR):
	mkdir -p $(TEST_DIR)

$(TEST_DIR)/test_router_buttons: src/button_fsm.c src/sys_ops.c tests/test_router_buttons.c | $(TEST_DIR)
	$(HOSTCC) $(ASAN_CFLAGS) $^ -o $@ $(ASAN_LDFLAGS)

clean:
	rm -rf $(BUILD_DIR) $(TEST_DIR)
