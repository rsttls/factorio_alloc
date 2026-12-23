#ifndef FA_TESTS_EARLY_LIB_H
#define FA_TESTS_EARLY_LIB_H

// What the fork handlers of the library do
enum { EARLY_IDLE, EARLY_ALLOCATE, EARLY_LOCK };

void early_set_fork_mode(int mode);
void early_work(void);

#endif
