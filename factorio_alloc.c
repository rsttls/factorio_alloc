#define _GNU_SOURCE
#include <errno.h>
#include <float.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <elf.h>
#include <pthread.h>
#include <signal.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <linux/futex.h>
#include <linux/mman.h>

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
#include "src/fa_cb_skip.c"
#include "src/fa_cb.c"
#include "src/fa_en_lazy.c"
#include "src/fa_en.c"
#include "src/fa_surf.c"
#include "src/fa_repack.c"
#include "src/fa_scout.c"
#include "src/fa_phase.c"
#include "src/fa_craft_mid.c"
#include "src/fa_eol.c"
#include "src/fa_eol_trace.c"
#include "src/fa_eol_dyn.c"
#include "src/fa_ins_motion.c"
#include "src/fa_ins_lab.c"
#include "src/fa_eol_win.c"
#include "src/fa_eol_pred.c"
#include "src/fa_eol_sort.c"
#include "src/fa_sp.c"
#include "src/fa_cn.c"
#include "src/fa_ln.c"
#include "src/fa_ac.c"
#include "src/fa_ac_relaxed.c"
#include "src/fa_coloc.c"
#include "src/fa_radar.c"
#include "src/fa_radar_scan.c"
#include "src/fa_chart_batch.c"
#include "src/fa_pollution_prefetch.c"
#include "src/fa_ac_blend.c"
#include "src/fa_ac_nurbs.c"
#include "src/fa_orbit_slots.c"
#include "src/fa_ac_fanout.c"
#include "src/fa_craft.c"
#include "src/fa_craft_items.c"
#include "src/fa_craft_step.c"
#include "src/fa_craft_flow.c"
#include "src/fa_tl_seek.c"
#include "src/fa_tl_schedule.c"
#include "src/fa_agt_idle.c"
#include "src/fa_surface_phase.c"
#include "src/fa_sp_chunks.c"
#include "src/fa_ac_spawn.c"
#include "src/fa_ins_stacks.c"
#include "src/fa_alloc.c"
