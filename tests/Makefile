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
# Tests write the whole usable size, which fortified builds report as overflow.
# The references have to round like the game, which never uses FMA, but some compilers
# use it by default
T_FLAGS   := -O2 -g -fPIE -pie -fno-builtin -U_FORTIFY_SOURCE -ffp-contract=off -Wall -Wextra \
             -Wno-free-nonheap-object -Wno-unused-function -pthread -Ilib
GCC_TEST_WARNINGS := -Wno-use-after-free -Wno-alloc-size-larger-than
C_TEST_WARNINGS   := $(if $(findstring clang,$(shell $(CC) --version)),,$(GCC_TEST_WARNINGS))
CXX_TEST_WARNINGS := $(if $(findstring clang,$(shell $(CXX) --version)),,$(GCC_TEST_WARNINGS))
HEADERS   := $(wildcard lib/*.h)

LIBS  := $(B)/libfa_release.so $(B)/libfa_test.so $(B)/libfa_ubsan.so $(B)/libfa_clang.so \
         $(B)/libfa_v3.so $(B)/libfa_v4.so
TESTS := $(addprefix $(B)/,$(basename $(notdir $(wildcard cases/*.c))) cxx_dyn cxx_static overlay sym_grouping_stripped)

# make sanitize: the programs with the sanitizer's malloc check our use of the
# game's memory, the ones in the _POOL lists run on our allocator
ASAN      := ac_blend ac_nurbs ac_spawn cb_skip chart_batch craft_checks craft_opt decoder_patch detours_cb en_lazy \
             en_parallel en_sparse en_window eol_sort eol_win flow_fanout hub_counts ins_stacks lab_slots orbit_slots poll_quad radar_opt \
             tt_view tl_front \
             radar_scan sp_chunks tl_schedule
ASAN_POOL := api callsite_promotion eol_pred random_single random_threads repack_inv size_classes tl_phase
TSAN      := cb_skip chart_batch craft_checks craft_opt en_lazy en_parallel en_sparse en_window eol_dyn flow_fanout hub_counts \
             lab_slots poll_quad radar_scan tl_schedule tt_view tl_front
TSAN_POOL := callsite_promotion invalid_free random_threads tl_phase
SAN_TESTS := $(ASAN:%=$(B)/asan_%) $(ASAN_POOL:%=$(B)/asan_pool_%) $(TSAN:%=$(B)/tsan_%) $(TSAN_POOL:%=$(B)/tsan_pool_%)

.PHONY: all test quick full matrix smoke huge sanitize clean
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

# Left out: hooks looked up by name have other struct names in the tests, and
# loops over an empty range start with null + offset
ASAN_FLAGS := -fsanitize=address,undefined -fno-sanitize=alignment,function,pointer-overflow -fno-sanitize-recover=undefined
TSAN_FLAGS := -fsanitize=thread
SAN_FLAGS  := -O1 -g -fno-omit-frame-pointer -ffp-contract=off -pthread -Ilib -w
SAN_TEST   := $(SAN_FLAGS) -fPIE -pie -fno-builtin -U_FORTIFY_SOURCE -L$(B) -Wl,--no-as-needed -Wl,-rpath,'$$ORIGIN'
RENAME     := -include lib/san_rename.h

$(B)/libfa_asan.so: $(TSRC) $(TDEPS) $(DEPS) | $(B)
	$(CLANG) $(SAN_FLAGS) $(ASAN_FLAGS) -march=native -shared -fPIC $(RENAME) $< -o $@ -ldl

$(B)/libfa_tsan.so: $(TSRC) $(TDEPS) $(DEPS) | $(B)
	$(CLANG) $(SAN_FLAGS) $(TSAN_FLAGS) -march=native -shared -fPIC $(RENAME) $< -o $@ -ldl

$(B)/asan_pool_%: cases/%.c $(HEADERS) $(B)/libfa_asan.so | $(B)
	$(CLANG) $(SAN_TEST) $(ASAN_FLAGS) $(RENAME) $< -o $@ -lfa_asan -ldl -lm

$(B)/tsan_pool_%: cases/%.c $(HEADERS) $(B)/libfa_tsan.so | $(B)
	$(CLANG) $(SAN_TEST) $(TSAN_FLAGS) $(RENAME) $< -o $@ -lfa_tsan -ldl -lm

$(B)/asan_%: cases/%.c $(HEADERS) $(B)/libfa_asan.so | $(B)
	$(CLANG) $(SAN_TEST) $(ASAN_FLAGS) $< -o $@ -lfa_asan -ldl -lm

$(B)/tsan_%: cases/%.c $(HEADERS) $(B)/libfa_tsan.so | $(B)
	$(CLANG) $(SAN_TEST) $(TSAN_FLAGS) $< -o $@ -lfa_tsan -ldl -lm

$(B)/%: cases/%.c $(HEADERS) | $(B)
	$(CC) $(T_FLAGS) $(C_TEST_WARNINGS) $< -o $@ -ldl

# Its constructor runs before the one of the preloaded allocator
$(B)/libearly.so: lib/early_lib.c lib/early_lib.h | $(B)
	$(CC) -O2 -g -fno-builtin -Wall -Wextra -shared -fPIC -pthread $< -o $@

$(B)/fork_handlers: cases/fork_handlers.c $(B)/libearly.so $(HEADERS) | $(B)
	$(CC) $(T_FLAGS) $(C_TEST_WARNINGS) $< -o $@ -L$(B) -learly -Wl,-rpath,'$$ORIGIN' -ldl

$(B)/sym_grouping_stripped: $(B)/sym_grouping
	$(STRIP) --strip-all -o $@ $<

$(B)/cxx_dyn: cases/cxx.cc $(HEADERS) | $(B)
	$(CXX) $(T_FLAGS) $(CXX_TEST_WARNINGS) $< -o $@

$(B)/overlay: cases/overlay.cc $(HEADERS) | $(B)
	$(CXX) $(T_FLAGS) $(CXX_TEST_WARNINGS) $< -o $@ -ldl

# Links libstdc++ statically like the Factorio binary
$(B)/cxx_static: cases/cxx.cc $(HEADERS) | $(B)
	$(CXX) $(T_FLAGS) $(CXX_TEST_WARNINGS) -static-libstdc++ -static-libgcc $< -o $@

$(B):
	mkdir -p $@

test: all
	./run.sh all_features

quick full matrix smoke huge: all
	./run.sh $@

sanitize: $(SAN_TESTS)
	SAN_TESTS="$(SAN_TESTS)" ./run.sh $@

clean:
	rm -rf $(B)
