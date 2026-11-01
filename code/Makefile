CC ?= cc
CPPFLAGS += -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -Isrc
CFLAGS ?= -O2 -g
CFLAGS += -std=c17 -Wall -Wextra -Wpedantic -Werror -pthread
LDLIBS += -pthread
BUILD ?= build
SOURCES := $(wildcard src/*.c)
OBJECTS := $(patsubst src/%.c,$(BUILD)/%.o,$(SOURCES))
TARGET := $(BUILD)/http-server
UNIT_SOURCES := tests/unit.c src/http.c src/files.c src/log.c

ifeq ($(shell uname -s),Linux)
SANITIZE_CFLAGS := -fno-pie
SANITIZE_LDFLAGS := -no-pie
endif

.PHONY: all test unit integration sanitize clean run
all: $(TARGET)

$(TARGET): $(OBJECTS)
	$(CC) $(CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(BUILD)/%.o: src/%.c
	@mkdir -p $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/unit-tests: $(UNIT_SOURCES) src/http.h src/files.h src/log.h
	@mkdir -p $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) $(UNIT_SOURCES) $(LDLIBS) -o $@

unit: $(BUILD)/unit-tests
	./$(BUILD)/unit-tests

integration: $(TARGET)
	python3 tests/integration.py $(abspath $(TARGET))

test: unit integration

sanitize:
	$(MAKE) BUILD=build/sanitize CFLAGS='-O1 -g -std=c17 -Wall -Wextra -Wpedantic -Werror -pthread -fsanitize=address,undefined -fno-omit-frame-pointer $(SANITIZE_CFLAGS)' LDFLAGS='-fsanitize=address,undefined $(SANITIZE_LDFLAGS)' test

run: $(TARGET)
	./$(TARGET) --root www

clean:
	rm -rf -- build

-include $(OBJECTS:.o=.d)
