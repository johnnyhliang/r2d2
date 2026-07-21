CC     ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -O2

.PHONY: all test clean

all: r2d2

r2d2: src/emu.c
	$(CC) $(CFLAGS) -o $@ $<

# Build the test-program generator, emit hello.bin, then run it on the emulator.
test: r2d2 tests/hello.bin
	@echo "=== running tests/hello.bin ==="
	./r2d2 tests/hello.bin

tests/hello.bin: tests/hello.c
	$(CC) $(CFLAGS) -o gen_hello tests/hello.c
	./gen_hello

clean:
	rm -f r2d2 gen_hello tests/hello.bin
