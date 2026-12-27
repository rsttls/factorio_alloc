# factorio_alloc test suite, see README.md in this directory
CC      ?= gcc
CXX     ?= g++
CLANG   ?= clang
STRIP   ?= strip
B       := build
SRC     := ../factorio_alloc.c
DEPS    := $(SRC) $(wildcard ../src/*.h ../src/*.c)
TSRC    := lib/fa_testing.c
TDEPS   := $(wildcard lib/*.c lib/*.h)

LIB_FLAGS := -O3 -march=native -fno-plt -Wall -Wextra -Werror -shared -fPIC -pthread -ldl
# Tests write the whole usable size, which fortified builds report as overflow
T_FLAGS   := -O2 -g -fPIE -pie -fno-builtin -U_FORTIFY_SOURCE -Wall -Wextra \
             -Wno-free-nonheap-object -Wno-unused-function -pthread -Ilib
GCC_TEST_WARNINGS := -Wno-use-after-free -Wno-alloc-size-larger-than
C_TEST_WARNINGS   := $(if $(findstring clang,$(shell $(CC) --version)),,$(GCC_TEST_WARNINGS))
CXX_TEST_WARNINGS := $(if $(findstring clang,$(shell $(CXX) --version)),,$(GCC_TEST_WARNINGS))
HEADERS   := $(wildcard lib/*.h)

LIBS  := $(B)/libfa_release.so $(B)/libfa_test.so $(B)/libfa_ubsan.so $(B)/libfa_clang.so \
         $(B)/libfa_v3.so $(B)/libfa_v4.so
TESTS := $(addprefix $(B)/,$(basename $(notdir $(wildcard cases/*.c))) cxx_dyn cxx_static overlay sym_grouping_stripped factorio-cb)

.PHONY: all test quick opts opts-build full matrix smoke huge clean
all: $(LIBS) $(TESTS)

# Release build, without test hooks
$(B)/libfa_release.so: $(DEPS) | $(B)
	$(CC) $(LIB_FLAGS) $(SRC) -o $@

# Only disassembled by check_prologue.sh, so they build on any CPU
$(B)/libfa_v%.so: $(DEPS) | $(B)
	$(CC) $(subst native,x86-64-v$*,$(LIB_FLAGS)) $(SRC) -o $@

$(B)/libfa_test.so: $(TSRC) $(TDEPS) $(DEPS) | $(B)
	$(CC) $(LIB_FLAGS) $< -o $@

$(B)/libfa_ubsan.so: $(TSRC) $(TDEPS) $(DEPS) | $(B)
	$(CC) -O1 -g -fno-plt -Wall -Wextra -Werror -shared -fPIC -pthread -ldl \
	      -fsanitize=undefined -fno-sanitize-recover=all $< -o $@

$(B)/libfa_clang.so: $(TSRC) $(TDEPS) $(DEPS) | $(B)
	$(CLANG) -O3 -march=native -fno-plt -Wall -Wextra -Werror -shared -fPIC -pthread -ldl -Wno-unknown-attributes $< -o $@

$(B)/%: cases/%.c $(HEADERS) | $(B)
	$(CC) $(T_FLAGS) $(C_TEST_WARNINGS) $< -o $@ -ldl

# Its constructor runs before the one of the preloaded allocator
$(B)/libearly.so: lib/early_lib.c lib/early_lib.h | $(B)
	$(CC) -O2 -g -fno-builtin -Wall -Wextra -shared -fPIC -pthread $< -o $@

$(B)/fork_handlers: cases/fork_handlers.c $(B)/libearly.so $(HEADERS) | $(B)
	$(CC) $(T_FLAGS) $(C_TEST_WARNINGS) $< -o $@ -L$(B) -learly -Wl,-rpath,'$$ORIGIN' -ldl

$(B)/sym_grouping_stripped: $(B)/sym_grouping
	$(STRIP) --strip-all -o $@ $<

# Exercise name-based detection using the existing synthetic worker.
$(B)/factorio-cb: $(B)/cb_startup
	ln -sf cb_startup $@

$(B)/cxx_dyn: cases/cxx.cc $(HEADERS) | $(B)
	$(CXX) $(T_FLAGS) $(CXX_TEST_WARNINGS) $< -o $@

$(B)/overlay: cases/overlay.cc $(HEADERS) | $(B)
	$(CXX) $(T_FLAGS) $(CXX_TEST_WARNINGS) $< -o $@ -ldl

# Links libstdc++ statically like the Factorio binary
$(B)/cxx_static: cases/cxx.cc $(HEADERS) | $(B)
	$(CXX) $(T_FLAGS) $(CXX_TEST_WARNINGS) -static-libstdc++ -static-libgcc $< -o $@

$(B):
	mkdir -p $@

test quick: all
	./run.sh quick

opts-build: $(addprefix $(B)/,libfa_test.so libfa_ubsan.so libfa_clang.so cb_layout eol_opt en_mapping en_sparse en_window radar_opt radar_scan)

opts: opts-build
	./run.sh opts

full matrix smoke huge: all
	./run.sh $@

clean:
	rm -rf $(B)
