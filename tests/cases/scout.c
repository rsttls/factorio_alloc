// Tests for FA_SCOUT walkers, pacing, EMA, dual scout threads, and live fork safety
#include "common.h"

static void test_live_fork_with_scouts(void) {
    int s1 = 0, s2 = 0;
    int rc = fa_test_scout_start_for_fork(&s1, &s2);
    if (rc == 1) {
        printf("  note: live fork scout test skipped (single core topology)\n");
        return;
    }
    REQUIRE(rc == 0 && s1 == 1, "scout0 started before fork");

    fflush(NULL);
    pid_t pid = fork();
    REQUIRE(pid >= 0, "fork while scout threads active");
    if (pid == 0) {
        int crc = fa_test_scout_check_after_fork();
        void *p = malloc(256);
        if (!p) _exit(10);
        memset(p, 0xab, 256);
        free(p);
        _exit(crc == 0 ? 0 : 1);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "child after live scout fork exited cleanly (st=%d)", WEXITSTATUS(st));
    CHECK(fa_test_scout_stop_after_fork() == 0, "parent scout shutdown and heap check clean");
}

int main(void) {
    if (!has_test_hooks()) {
        printf("scout: needs an FA_TESTING build, skipping\n");
        return test_finish("scout");
    }

    CHECK(fa_test_scout_walk_eol_full() == 0, "Scout modes, calibration, fill budget, lead, cycle, sentinel");
    CHECK(fa_test_scout_pacing_and_ema() == 0, "scout pacing, EMA, surface eviction, ENM stride");

    // 15x start/dispatch/shutdown lifecycle for thr=1
    int s2 = 0;
    int r1 = fa_test_scout_threads_and_dispatch(1, 15, &s2);
    CHECK(r1 == 0 || r1 == 1, "scout thr=1 15x lifecycle and dispatch (rc=%d)", r1);
    CHECK(s2 == 0, "thr=1 does not start scout2");

    // 5x start/dispatch/shutdown lifecycle for thr=2 (dual scout)
    int s2_dual = 0;
    int r2 = fa_test_scout_threads_and_dispatch(2, 5, &s2_dual);
    CHECK(r2 == 0 || r2 == 1, "scout thr=2 5x lifecycle and dispatch (rc=%d)", r2);

    // Live fork while scout0 and scout2 are running
    test_live_fork_with_scouts();

    // Verify scout2_walk_ring exits cleanly on epoch change while state stays 2
    CHECK(fa_test_scout2_epoch_exit() == 0, "scout2_walk_ring exits on epoch change");
    CHECK(fa_test_scout_hardening() == 0, "scout ep16 wrap, FFM PROT_NONE guard, shutdown race");
    CHECK(fa_test_scout_autotune() == 0, "scout online A/B auto-tune and per-surface lag backoff");
    CHECK(fa_test_scout_enm11_cat() == 0, "scout 1.1 ENM category walk");

    heap_check("end");
    return test_finish("scout");
}
