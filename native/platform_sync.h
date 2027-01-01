#ifndef FAAD2_NATIVE_PLATFORM_SYNC_H
#define FAAD2_NATIVE_PLATFORM_SYNC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
  #include <process.h>
  #include <stdlib.h>

  typedef CRITICAL_SECTION faad2_mutex_t;
  typedef CONDITION_VARIABLE faad2_cond_t;
  typedef HANDLE faad2_thread_t;
  typedef void (*faad2_thread_fn)(void *arg);

  typedef struct faad2_thread_start {
    faad2_thread_fn fn;
    void *arg;
  } faad2_thread_start;

  static inline unsigned __stdcall faad2_thread_trampoline(void *param) {
    faad2_thread_start *s = (faad2_thread_start *)param;
    faad2_thread_fn fn = s->fn;
    void *arg = s->arg;
    free(s);
    fn(arg);
    return 0;
  }

  static inline void faad2_mutex_init(faad2_mutex_t *m) { InitializeCriticalSection(m); }
  static inline void faad2_mutex_destroy(faad2_mutex_t *m) { DeleteCriticalSection(m); }
  static inline void faad2_mutex_lock(faad2_mutex_t *m) { EnterCriticalSection(m); }
  static inline void faad2_mutex_unlock(faad2_mutex_t *m) { LeaveCriticalSection(m); }

  static inline void faad2_cond_init(faad2_cond_t *c) { InitializeConditionVariable(c); }
  static inline void faad2_cond_destroy(faad2_cond_t *c) { (void)c; }
  static inline void faad2_cond_wait(faad2_cond_t *c, faad2_mutex_t *m) {
    SleepConditionVariableCS(c, m, INFINITE);
  }
  static inline void faad2_cond_signal(faad2_cond_t *c) { WakeConditionVariable(c); }
  static inline void faad2_cond_broadcast(faad2_cond_t *c) { WakeAllConditionVariable(c); }

  static inline bool faad2_thread_create(
    faad2_thread_t *t,
    faad2_thread_fn fn,
    void *arg,
    size_t stack_size
  ) {
    faad2_thread_start *s = (faad2_thread_start *)malloc(sizeof(faad2_thread_start));
    if (!s) return false;
    s->fn = fn;
    s->arg = arg;
    uintptr_t h = _beginthreadex(
      NULL,
      (unsigned)stack_size,
      faad2_thread_trampoline,
      s,
      0,
      NULL
    );
    if (h == 0) {
      free(s);
      return false;
    }
    *t = (HANDLE)h;
    return true;
  }

  static inline void faad2_thread_join(faad2_thread_t t) {
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
  }

  static inline uint32_t faad2_cpu_count(void) {
    SYSTEM_INFO sysinfo;
    GetSystemInfo(&sysinfo);
    return sysinfo.dwNumberOfProcessors > 0 ? (uint32_t)sysinfo.dwNumberOfProcessors : 1u;
  }

#else
  #include <pthread.h>
  #include <stdlib.h>
  #include <unistd.h>

  typedef pthread_mutex_t faad2_mutex_t;
  typedef pthread_cond_t faad2_cond_t;
  typedef pthread_t faad2_thread_t;
  typedef void (*faad2_thread_fn)(void *arg);

  typedef struct faad2_thread_start {
    faad2_thread_fn fn;
    void *arg;
  } faad2_thread_start;

  static inline void *faad2_thread_trampoline(void *param) {
    faad2_thread_start *s = (faad2_thread_start *)param;
    faad2_thread_fn fn = s->fn;
    void *arg = s->arg;
    free(s);
    fn(arg);
    return NULL;
  }

  static inline void faad2_mutex_init(faad2_mutex_t *m) { pthread_mutex_init(m, NULL); }
  static inline void faad2_mutex_destroy(faad2_mutex_t *m) { pthread_mutex_destroy(m); }
  static inline void faad2_mutex_lock(faad2_mutex_t *m) { pthread_mutex_lock(m); }
  static inline void faad2_mutex_unlock(faad2_mutex_t *m) { pthread_mutex_unlock(m); }

  static inline void faad2_cond_init(faad2_cond_t *c) { pthread_cond_init(c, NULL); }
  static inline void faad2_cond_destroy(faad2_cond_t *c) { pthread_cond_destroy(c); }
  static inline void faad2_cond_wait(faad2_cond_t *c, faad2_mutex_t *m) {
    pthread_cond_wait(c, m);
  }
  static inline void faad2_cond_signal(faad2_cond_t *c) { pthread_cond_signal(c); }
  static inline void faad2_cond_broadcast(faad2_cond_t *c) { pthread_cond_broadcast(c); }

  static inline bool faad2_thread_create(
    faad2_thread_t *t,
    faad2_thread_fn fn,
    void *arg,
    size_t stack_size
  ) {
    faad2_thread_start *s = (faad2_thread_start *)malloc(sizeof(faad2_thread_start));
    if (!s) return false;
    s->fn = fn;
    s->arg = arg;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (stack_size > 0) {
      pthread_attr_setstacksize(&attr, stack_size);
    }
    int rc = pthread_create(t, &attr, faad2_thread_trampoline, s);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
      free(s);
      return false;
    }
    return true;
  }

  static inline void faad2_thread_join(faad2_thread_t t) {
    pthread_join(t, NULL);
  }

  static inline uint32_t faad2_cpu_count(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (uint32_t)n : 1u;
  }
#endif

/* 2 MB worker stack (important for musl/Alpine where default stack is ~128 KB) */
#define FAAD2_WORKER_STACK_SIZE (2u * 1024u * 1024u)

#endif
