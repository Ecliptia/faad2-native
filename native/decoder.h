#ifndef FAAD2_NATIVE_DECODER_H
#define FAAD2_NATIVE_DECODER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <node_api.h>

#include "neaacdec.h"
#include "platform_sync.h"
#include "async_dispatch.h"

#define FAAD2_INPUT_PAD 64
#define FAAD2_INITIAL_SCRATCH 8192
#define FAAD2_DEFAULT_MAX_QUEUE 256

typedef enum Faad2OutputFormat {
  FAAD2_OUT_FLOAT32 = 0,
  FAAD2_OUT_INT16 = 1,
  FAAD2_OUT_PLANAR = 2
} Faad2OutputFormat;

typedef enum Faad2NullReason {
  FAAD2_REASON_NONE = 0,
  FAAD2_REASON_PRIMING = 1,
  FAAD2_REASON_ERROR = 2,
  FAAD2_REASON_DESTROYED = 3,
  FAAD2_REASON_EMPTY = 4
} Faad2NullReason;

struct Faad2Decoder {
  faad2_mutex_t lock;
  NeAACDecHandle handle;
  bool initialized;
  bool destroyed;
  bool finalized;
  bool in_flight;
  uint32_t sample_rate;
  uint8_t channels;
  uint8_t last_error_code;
  Faad2NullReason last_null_reason;
  uint8_t *scratch_buf;
  size_t scratch_cap;
  uint32_t pending_async_jobs;
  uint32_t queued_jobs;
  uint32_t max_queue_size;
  Faad2AsyncJob *job_head;
  Faad2AsyncJob *job_tail;
  napi_ref self_ref;
};

void faad2_float_to_int16_exact(const float *src, int16_t *dst, size_t count);
const char *faad2_null_reason_str(Faad2NullReason reason);

Faad2Decoder *faad2_decoder_create(uint32_t max_queue_size);
void faad2_decoder_free(Faad2Decoder *dec);
void faad2_decoder_release_handle_unlocked(Faad2Decoder *dec);
void faad2_decoder_destroy(napi_env env, Faad2Decoder *dec);

bool faad2_extract_asc(const uint8_t *data, size_t len, uint8_t out_asc[2]);
void faad2_strip_adts(const uint8_t *data, size_t len, const uint8_t **out_ptr, size_t *out_len);

napi_status faad2_decoder_configure_js(
  napi_env env,
  Faad2Decoder *dec,
  const uint8_t *data,
  size_t len,
  bool auto_detect
);

napi_value faad2_decoder_decode_sync_js(
  napi_env env,
  Faad2Decoder *dec,
  const uint8_t *data,
  size_t len,
  Faad2OutputFormat format
);

napi_value faad2_decoder_decode_async_js(
  napi_env env,
  napi_value this_arg,
  Faad2Decoder *dec,
  const Faad2FrameInput *raw_inputs,
  size_t frame_count,
  bool is_batch,
  Faad2OutputFormat format,
  bool include_status
);

#endif
