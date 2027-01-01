#ifndef FAAD2_NATIVE_THREAD_POOL_H
#define FAAD2_NATIVE_THREAD_POOL_H

#include <stdbool.h>
#include <stdint.h>

typedef void (*faad2_task_fn)(void *arg);

/* Configures the process-wide pool size before first lazy start (clamped 1..64).
   Returns the effective configured thread count. */
uint32_t faad2_pool_configure(uint32_t requested_threads);

/* Returns current configured thread count (or active count once started). */
uint32_t faad2_pool_get_thread_count(void);

/* Submits a task to the process-wide thread pool (lazy-starts on first call). */
bool faad2_pool_submit(faad2_task_fn fn, void *arg);

#endif
