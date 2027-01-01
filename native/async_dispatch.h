#ifndef FAAD2_NATIVE_ASYNC_DISPATCH_H
#define FAAD2_NATIVE_ASYNC_DISPATCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <node_api.h>

#include "platform_sync.h"

typedef struct Faad2Decoder Faad2Decoder;

typedef struct Faad2FrameInput {
  uint8_t *data;   /* owned copy, ADTS-stripped, padded with FAAD2_INPUT_PAD zero bytes */
  size_t len;      /* payload length without padding */
} Faad2FrameInput;

typedef struct Faad2FrameOutput {
  bool valid;
  uint8_t error_code;
  uint8_t null_reason;
  uint32_t sample_rate;
  uint8_t channels;
  uint32_t samples_per_channel;
  size_t total_samples;
  void *data;      /* float* for FLOAT32/PLANAR (interleaved or contiguous planes), int16_t* for INT16 */
} Faad2FrameOutput;

typedef struct Faad2EnvState Faad2EnvState;

typedef struct Faad2AsyncJob {
  Faad2Decoder *dec;
  Faad2EnvState *env_state;
  napi_deferred deferred;
  uint32_t format;
  bool is_batch;
  bool include_status;
  bool cancelled;
  size_t frame_count;
  Faad2FrameInput *inputs;
  Faad2FrameOutput *outputs;
  struct Faad2AsyncJob *next;
} Faad2AsyncJob;

struct Faad2EnvState {
  napi_env env;
  napi_threadsafe_function tsfn;
  faad2_mutex_t lock;
  Faad2AsyncJob *completed_head;
  Faad2AsyncJob *completed_tail;
  bool notify_scheduled;
  bool closing;
  uint32_t active_jobs;
  uint32_t refcount; /* 1 for the env itself + 1 per in-flight/queued job */
};

/* Creates and registers per-env state via napi_set_instance_data + cleanup hook. */
Faad2EnvState *faad2_env_state_init(napi_env env);

/* Retrieves per-env state registered for this N-API env. */
Faad2EnvState *faad2_env_state_get(napi_env env);

/* Adds/releases a reference to env_state (thread-safe). Frees when refcount hits 0. */
void faad2_env_state_ref(Faad2EnvState *state);
void faad2_env_state_unref(Faad2EnvState *state);

/* Marks a job as active on the JS thread (refs TSFN when active_jobs transitions 0 -> 1). */
void faad2_env_state_job_started(Faad2EnvState *state);

/* Called from worker thread OR main thread (on destroy cancel) to enqueue a finished job
   for batched JS delivery. If env is closing, discards job without calling N-API. */
void faad2_env_state_complete_job(Faad2EnvState *state, Faad2AsyncJob *job);

/* Returns true if the env is currently closing (thread-safe). */
bool faad2_env_state_is_closing(Faad2EnvState *state);

/* Frees all C memory owned by a job. */
void faad2_async_job_free(Faad2AsyncJob *job);

#endif
