# Portable C11 build for the EGO One face core and protocol.
#   make        -> build/ego-face-c
#   make test   -> run the unit tests, print the check count
#   make clean

CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -Wall -Wextra -Werror -Iinclude
LDLIBS  ?= -lm
BUILD   := build

CORE    := src/ego_face.c src/ego_proto.c
TESTS   := $(BUILD)/test_face $(BUILD)/test_proto

.PHONY: all test clean

all: $(BUILD)/ego-face-c

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/ego-face-c: src/main.c $(CORE) include/ego_face.h include/ego_proto.h src/font_data.h | $(BUILD)
	$(CC) $(CFLAGS) -o $@ src/main.c $(CORE) $(LDLIBS)

$(BUILD)/test_face: tests/test_face.c $(CORE) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ tests/test_face.c $(CORE) $(LDLIBS)

$(BUILD)/test_proto: tests/test_proto.c $(CORE) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ tests/test_proto.c $(CORE) $(LDLIBS)

test: $(TESTS)
	@$(BUILD)/test_face
	@$(BUILD)/test_proto

clean:
	rm -rf $(BUILD)
