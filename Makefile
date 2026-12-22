CC := gcc
BUILD_DIR ?= NVGuard/build
OBJ_DIR ?= $(BUILD_DIR)/obj
TARGET := $(BUILD_DIR)/NVGuard.exe
SRCS := $(wildcard NVGuard/src/*.c)
HDRS := $(wildcard NVGuard/src/*.h)
OBJS := $(patsubst NVGuard/src/%.c,$(OBJ_DIR)/%.o,$(SRCS))
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror -DUNICODE -D_UNICODE -municode -static
LDFLAGS ?= -Wl,--no-insert-timestamp
LDLIBS ?= -ladvapi32 -lcfgmgr32 -lsetupapi

all: $(TARGET)

$(TARGET): $(OBJS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

$(OBJ_DIR)/%.o: NVGuard/src/%.c $(HDRS) | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR) $(OBJ_DIR):
	mkdir -p $@

clean:
	rm -rf $(OBJ_DIR) $(TARGET)

.PHONY: all clean
