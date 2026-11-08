# dcnotes - a light Markdown notes tool for the terminal
CC       ?= gcc
PREFIX   ?= /usr/local
CPPFLAGS += -D_GNU_SOURCE -Isrc
STD      := -std=c17
WARN     := -Wall -Wextra -Wpedantic -Wshadow -Wformat=2 -Wno-format-nonliteral

SRC      := $(wildcard src/*.c)
HDR      := $(wildcard src/*.h)
LIB_SRC  := $(filter-out src/main.c,$(SRC))

OPT             ?= -O2
RELEASE_CFLAGS  := $(STD) $(OPT) -flto=auto -s $(WARN) -D_FORTIFY_SOURCE=2 \
                   -ffunction-sections -fdata-sections \
                   -fno-asynchronous-unwind-tables -fno-unwind-tables -fno-ident
RELEASE_LDFLAGS := -flto=auto -s -Wl,--gc-sections -Wl,-O1 -Wl,--as-needed -Wl,--hash-style=gnu \
                   -Wl,--build-id=none

DEBUG_CFLAGS    := $(STD) -O0 -g3 $(WARN) -fsanitize=address,undefined -fno-omit-frame-pointer
DEBUG_LDFLAGS   := -fsanitize=address,undefined

.PHONY: all release debug test fuzz bench clean install uninstall

all: release

release: dcnotes

dcnotes: $(SRC) $(HDR)
	$(CC) $(CPPFLAGS) $(RELEASE_CFLAGS) $(SRC) -o $@ $(RELEASE_LDFLAGS)

debug: dcnotes-debug

dcnotes-debug: $(SRC) $(HDR)
	$(CC) $(CPPFLAGS) $(DEBUG_CFLAGS) $(SRC) -o $@ $(DEBUG_LDFLAGS)

# -DDN_TEST compiles in the crash and fault hooks of save.c
build/tests: $(LIB_SRC) $(HDR) tests/test.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) -DDN_TEST $(DEBUG_CFLAGS) $(LIB_SRC) tests/test.c -o $@ $(DEBUG_LDFLAGS)

build/fuzz: $(LIB_SRC) $(HDR) tests/fuzz.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(DEBUG_CFLAGS) -O1 $(LIB_SRC) tests/fuzz.c -o $@ $(DEBUG_LDFLAGS)

test: build/tests dcnotes-debug
	ASAN_OPTIONS=detect_leaks=1 ./build/tests ./dcnotes-debug

fuzz: build/fuzz
	ASAN_OPTIONS=detect_leaks=1 ./build/fuzz $(FUZZ_ARGS)

build/bench: $(LIB_SRC) $(HDR) tests/bench.c
	@mkdir -p build
	$(CC) $(CPPFLAGS) $(STD) -O2 $(WARN) $(LIB_SRC) tests/bench.c -o $@

bench: build/bench dcnotes
	./build/bench $(or $(BENCH_ARGS),10000) ./dcnotes

install: dcnotes
	install -D -m 0755 dcnotes $(DESTDIR)$(PREFIX)/bin/dcnotes

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/dcnotes

clean:
	rm -rf dcnotes dcnotes-debug build
