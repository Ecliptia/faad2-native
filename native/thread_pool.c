#include "thread_pool.h"
#include "platform_sync.h"

#include <stdlib.h>

typedef struct Faad2TaskNode {
  faad2_task_fn fn;
  void *arg;
  struct Faad2TaskNode *next;
} Faad2TaskNode;

typedef struct Faad2ThreadPool {
  bool mutex_ready;
  bool started;
  bool shutting_down;
  uint32_t configured_threads;
  uint32_t thread_count;
  faad2_thread_t *threads;
  faad2_mutex_t lock;
  faad2_cond_t has_work;
  Faad2TaskNode *head;
  Faad2TaskNode *tail;
} Faad2ThreadPool;

static Faad2ThreadPool g_pool = { 0 };

#ifdef _WIN32
static INIT_ONCE g_pool_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK init_pool_mutex_win(PINIT_ONCE once, PVOID param, PVOID *ctx) {
  (void)once;
  (void)param;
  (void)ctx;
  faad2_mutex_init(&g_pool.lock);
  faad2_cond_init(&g_pool.has_work);
  g_pool.mutex_ready = true;
  return TRUE;
}
static void ensure_pool_mutex(void) {
  InitOnceExecuteOnce(&g_pool_once, init_pool_mutex_win, NULL, NULL);
}
#else
static pthread_once_t g_pool_once = PTHREAD_ONCE_INIT;
static void init_pool_mutex_posix(void) {
  faad2_mutex_init(&g_pool.lock);
  faad2_cond_init(&g_pool.has_work);
  g_pool.mutex_ready = true;
}
static void ensure_pool_mutex(void) {
  pthread_once(&g_pool_once, init_pool_mutex_posix);
}
#endif

static uint32_t clamp_threads(uint32_t n) {
  if (n < 1u) return 1u;
  if (n > 64u) return 64u;
  return n;
}

static uint32_t default_thread_count(void) {
  const char *env_val = getenv("FAAD2_NATIVE_THREADS");
  if (env_val != NULL && env_val[0] != '\0') {
    int parsed = atoi(env_val);
    if (parsed > 0) {
      return clamp_threads((uint32_t)parsed);
    }
  }
  uint32_t cpus = faad2_cpu_count();
  if (cpus > 4u) return 4u;
  return clamp_threads(cpus);
}

static void worker_loop(void *arg) {
  (void)arg;
  for (;;) {
    faad2_mutex_lock(&g_pool.lock);
    while (g_pool.head == NULL && !g_pool.shutting_down) {
      faad2_cond_wait(&g_pool.has_work, &g_pool.lock);
    }
    if (g_pool.head == NULL && g_pool.shutting_down) {
      faad2_mutex_unlock(&g_pool.lock);
      break;
    }
    Faad2TaskNode *node = g_pool.head;
    g_pool.head = node->next;
    if (g_pool.head == NULL) {
      g_pool.tail = NULL;
    }
    faad2_mutex_unlock(&g_pool.lock);

    faad2_task_fn fn = node->fn;
    void *task_arg = node->arg;
    free(node);
    fn(task_arg);
  }
}

static void shutdown_pool_atexit(void) {
  if (!g_pool.mutex_ready) return;
  faad2_mutex_lock(&g_pool.lock);
  if (!g_pool.started || g_pool.shutting_down) {
    faad2_mutex_unlock(&g_pool.lock);
    return;
  }
  g_pool.shutting_down = true;
  uint32_t count = g_pool.thread_count;
  faad2_thread_t *threads = g_pool.threads;
  g_pool.threads = NULL;
  g_pool.thread_count = 0;
  faad2_cond_broadcast(&g_pool.has_work);
  faad2_mutex_unlock(&g_pool.lock);

  for (uint32_t i = 0; i < count; i++) {
    faad2_thread_join(threads[i]);
  }
  free(threads);
}

static bool ensure_pool_started_locked(void) {
  if (g_pool.started) {
    return !g_pool.shutting_down;
  }
  uint32_t count = g_pool.configured_threads > 0 ? g_pool.configured_threads : default_thread_count();
  count = clamp_threads(count);
  faad2_thread_t *threads = (faad2_thread_t *)calloc(count, sizeof(faad2_thread_t));
  if (threads == NULL) {
    return false;
  }

  uint32_t created = 0;
  for (uint32_t i = 0; i < count; i++) {
    if (!faad2_thread_create(&threads[i], worker_loop, NULL, FAAD2_WORKER_STACK_SIZE)) {
      break;
    }
    created++;
  }

  if (created == 0) {
    free(threads);
    return false;
  }

  g_pool.threads = threads;
  g_pool.thread_count = created;
  g_pool.configured_threads = created;
  g_pool.started = true;
  g_pool.shutting_down = false;
  atexit(shutdown_pool_atexit);
  return true;
}

uint32_t faad2_pool_configure(uint32_t requested_threads) {
  ensure_pool_mutex();
  faad2_mutex_lock(&g_pool.lock);
  if (!g_pool.started) {
    g_pool.configured_threads = requested_threads == 0 ? default_thread_count() : clamp_threads(requested_threads);
  }
  uint32_t effective = g_pool.started ? g_pool.thread_count : g_pool.configured_threads;
  faad2_mutex_unlock(&g_pool.lock);
  return effective;
}

uint32_t faad2_pool_get_thread_count(void) {
  ensure_pool_mutex();
  faad2_mutex_lock(&g_pool.lock);
  uint32_t effective = g_pool.started
    ? g_pool.thread_count
    : (g_pool.configured_threads > 0 ? g_pool.configured_threads : default_thread_count());
  faad2_mutex_unlock(&g_pool.lock);
  return effective;
}

bool faad2_pool_submit(faad2_task_fn fn, void *arg) {
  if (fn == NULL) return false;
  ensure_pool_mutex();

  Faad2TaskNode *node = (Faad2TaskNode *)malloc(sizeof(Faad2TaskNode));
  if (node == NULL) return false;
  node->fn = fn;
  node->arg = arg;
  node->next = NULL;

  faad2_mutex_lock(&g_pool.lock);
  if (!ensure_pool_started_locked()) {
    faad2_mutex_unlock(&g_pool.lock);
    free(node);
    return false;
  }
  if (g_pool.tail != NULL) {
    g_pool.tail->next = node;
    g_pool.tail = node;
  } else {
    g_pool.head = node;
    g_pool.tail = node;
  }
  faad2_cond_signal(&g_pool.has_work);
  faad2_mutex_unlock(&g_pool.lock);
  return true;
}
