CC      := gcc
CFLAGS  := -std=c11 -Wall -Wextra -Werror -O2 -Iinclude

CORE_SRCS := src/pager.c src/catalog.c src/btree.c src/table.c \
             src/sql.c src/executor.c src/db.c

BUILD_DIR := build

ifeq ($(OS),Windows_NT)
  EXE      := .exe
  MKDIR_P  := if not exist "$(BUILD_DIR)" mkdir "$(BUILD_DIR)"
  RM_RF    := if exist "$(BUILD_DIR)" rmdir /S /Q "$(BUILD_DIR)"
else
  EXE      :=
  MKDIR_P  := mkdir -p $(BUILD_DIR)
  RM_RF    := rm -rf $(BUILD_DIR)
endif

CLI_BIN   := $(BUILD_DIR)/minisqlite$(EXE)
DEMO_BIN  := $(BUILD_DIR)/embed_demo$(EXE)
TEST_BIN  := $(BUILD_DIR)/test_db$(EXE)

.PHONY: all test clean

all: $(CLI_BIN) $(DEMO_BIN) $(TEST_BIN)

$(BUILD_DIR):
	$(MKDIR_P)

$(CLI_BIN): $(CORE_SRCS) src/main.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(CORE_SRCS) src/main.c -o $@

$(DEMO_BIN): $(CORE_SRCS) examples/embed_demo.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(CORE_SRCS) examples/embed_demo.c -o $@

$(TEST_BIN): $(CORE_SRCS) tests/test_db.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(CORE_SRCS) tests/test_db.c -o $@

test: $(TEST_BIN)
	./$(TEST_BIN)

clean:
	$(RM_RF)
