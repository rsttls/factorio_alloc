CC      ?= gcc
CFLAGS  ?= -O3 -march=native -Wall -Wextra -Werror
FA_FLAGS := -fno-plt -shared -fPIC
LDFLAGS ?= -pthread -ldl
SRCS    := factorio_alloc.c $(wildcard src/*.h src/*.c)
TARGET  := libfactorio_alloc.so

PORTABLE_ARCH   ?= x86-64
PORTABLE_TARGET ?= libfactorio_alloc_portable.so
PORTABLE_CFLAGS := -O3 -march=$(PORTABLE_ARCH) -Wall -Wextra -Werror

.PHONY: all portable test clean
all: $(TARGET)

$(TARGET): $(SRCS)
	$(CC) $(CFLAGS) $(FA_FLAGS) factorio_alloc.c -o $@ $(LDFLAGS)

portable: $(PORTABLE_TARGET)

$(PORTABLE_TARGET): $(SRCS) Makefile
	$(CC) $(PORTABLE_CFLAGS) $(FA_FLAGS) factorio_alloc.c -o $@ $(LDFLAGS)

test:
	$(MAKE) -C tests test

clean:
	rm -f $(TARGET) $(PORTABLE_TARGET)
	$(MAKE) -C tests clean
