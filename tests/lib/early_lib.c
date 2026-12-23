// Library linked by fork_handlers. Its constructor runs before the one of the
// preloaded allocator, like in any library that the game links.
#include <pthread.h>
#include <stdlib.h>
#include "early_lib.h"

static pthread_mutex_t lib_lock = PTHREAD_MUTEX_INITIALIZER;
static int fork_mode;

static void allocate(void) {
    void *p = malloc(777);
    void *q = malloc(100000);
    if (!p || !q) abort();
    free(p);
    free(q);
}

static void on_prepare(void) {
    if (fork_mode == EARLY_ALLOCATE) allocate();
    if (fork_mode == EARLY_LOCK) pthread_mutex_lock(&lib_lock);
}

static void on_parent(void) {
    if (fork_mode == EARLY_ALLOCATE) allocate();
    if (fork_mode == EARLY_LOCK) pthread_mutex_unlock(&lib_lock);
}

static void on_child(void) {
    if (fork_mode == EARLY_ALLOCATE) allocate();
    if (fork_mode == EARLY_LOCK) pthread_mutex_unlock(&lib_lock);
}

void early_set_fork_mode(int mode) {
    fork_mode = mode;
}

// Allocates under the library lock, like a library that grows a table
void early_work(void) {
    pthread_mutex_lock(&lib_lock);
    allocate();
    pthread_mutex_unlock(&lib_lock);
}

__attribute__((constructor))
static void early_init(void) {
    // glibc allocates here while it holds the environment lock
    if (getenv("FA_TEST_EARLY_SETENV")) setenv("FA_TEST_EARLY_SETENV", "a longer value", 1);
    if (pthread_atfork(on_prepare, on_parent, on_child) != 0) abort();
}
