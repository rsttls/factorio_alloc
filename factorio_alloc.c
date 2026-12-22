#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <elf.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/futex.h>
#include <linux/mman.h>

#ifndef NT_GNU_BUILD_ID
#define NT_GNU_BUILD_ID 3
#endif

#ifndef MAP_HUGE_SHIFT
#define MAP_HUGE_SHIFT 26
#endif
#ifndef MAP_HUGE_1GB
#define MAP_HUGE_1GB (30 << MAP_HUGE_SHIFT)
#endif
#ifndef MADV_COLLAPSE
#define MADV_COLLAPSE 25
#endif

// ============================================================================
// factorio_alloc — Custom Linux LD_PRELOAD Allocator for Factorio (1.1 & 2.0+)
// Unity build entry point including modular components from src/.
// ============================================================================

#include "src/fa_types.h"
#include "src/fa_unwrap.c"
#include "src/fa_sym.c"
#include "src/fa_pool.c"
#include "src/fa_factorio.c"
#include "src/fa_cb.c"
#include "src/fa_tl.c"
#include "src/fa_thread_pin.c"
#include "src/fa_pgsp_trace.c"
#include "src/fa_pgsp_plan.c"
#include "src/fa_pgsp.c"
#include "src/fa_auto_pgsp.c"
#include "src/fa_scout.c"
#include "src/fa_alloc.c"
