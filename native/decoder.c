#include "decoder.h"
#include "thread_pool.h"

#include <stdlib.h>
#include <string.h>

static bool ensure_scratch_capacity(Faad2Decoder *dec, size_t required) {
  if (required <= dec->scratch_cap && dec->scratch_buf != NULL) {
    return true;
  }
  size_t next_cap = dec->scratch_cap > 0 ? dec->scratch_cap : FAAD2_INITIAL_SCRATCH;
  while (next_cap < required) {
    if (next_cap > SIZE_MAX / 2) {
      next_cap = required;
      break;
    }
    next_cap *= 2;
  }
  uint8_t *next_buf = (uint8_t *)realloc(dec->scratch_buf, next_cap);
  if (next_buf == NULL) {
    return false;
  }
  dec->scratch_buf = next_buf;
  dec->scratch_cap = next_cap;
  return true;
}

Faad2Decoder *faad2_decoder_create(uint32_t max_queue_size) {
  Faad2Decoder *dec = (Faad2Decoder *)calloc(1, sizeof(Faad2Decoder));
  if (dec == NULL) {
    return NULL;
  }
  faad2_mutex_init(&dec->lock);
  dec->max_queue_size = max_queue_size > 0 ? max_queue_size : FAAD2_DEFAULT_MAX_QUEUE;
  return dec;
}

void faad2_decoder_release_handle_unlocked(Faad2Decoder *dec) {
  if (dec == NULL) {
    return;
  }
  if (dec->handle != NULL) {
    NeAACDecClose(dec->handle);
    dec->handle = NULL;
  }
  dec->initialized = false;
  dec->sample_rate = 0;
  dec->channels = 0;
  dec->last_error_code = 0;
  if (!dec->destroyed) {
    dec->last_null_reason = FAAD2_REASON_NONE;
  }
}

void faad2_decoder_free(Faad2Decoder *dec) {
  if (dec == NULL) {
    return;
  }
  faad2_decoder_release_handle_unlocked(dec);
  free(dec->scratch_buf);
  dec->scratch_buf = NULL;
  dec->scratch_cap = 0;
  faad2_mutex_destroy(&dec->lock);
  free(dec);
}

bool faad2_extract_asc(const uint8_t *data, size_t len, uint8_t out_asc[2]) {
  if (data == NULL) {
    return false;
  }
  if (len >= 7) {
    uint16_t syncword = (uint16_t)(((uint16_t)data[0] << 4) | (data[1] >> 4));
    if (syncword == 0xFFF) {
      uint8_t profile = (uint8_t)(((data[2] >> 6) & 0x03) + 1);
      uint8_t sample_rate_index = (uint8_t)((data[2] >> 2) & 0x0F);
      uint8_t channel_config = (uint8_t)(((data[2] & 0x01) << 2) | ((data[3] >> 6) & 0x03));
      out_asc[0] = (uint8_t)((profile << 3) | (sample_rate_index >> 1));
      out_asc[1] = (uint8_t)(((sample_rate_index & 0x01) << 7) | (channel_config << 3));
      return true;
    }
  }
  if (len >= 2) {
    out_asc[0] = data[0];
    out_asc[1] = data[1];
    return true;
  }
  return false;
}

void faad2_strip_adts(const uint8_t *data, size_t len, const uint8_t **out_ptr, size_t *out_len) {
  if (data == NULL || len == 0) {
    *out_ptr = data;
    *out_len = 0;
    return;
  }
  if (len >= 7) {
    uint16_t syncword = (uint16_t)(((uint16_t)data[0] << 4) | (data[1] >> 4));
    if (syncword == 0xFFF) {
      uint8_t protection_absent = (uint8_t)(data[1] & 0x01);
      size_t header_size = protection_absent ? 7 : 9;
      if (len < header_size) {
        *out_ptr = data + len;
        *out_len = 0;
        return;
      }
      *out_ptr = data + header_size;
      *out_len = len - header_size;
      return;
    }
  }
  *out_ptr = data;
  *out_len = len;
}

void faad2_float_to_int16_exact(const float *src, int16_t *dst, size_t count) {
  for (size_t i = 0; i < count; i++) {
    float s = src[i];
    if (!(s >= -1.0f)) {
      s = (s < -1.0f) ? -1.0f : 0.0f;
    } else if (s > 1.0f) {
      s = 1.0f;
    }
    double sd = (double)s;
    dst[i] = (int16_t)(sd * 32767.0);
  }
}

const char *faad2_null_reason_str(Faad2NullReason reason) {
  switch (reason) {
    case FAAD2_REASON_PRIMING: return "priming";
    case FAAD2_REASON_ERROR: return "error";
    case FAAD2_REASON_DESTROYED: return "destroyed";
    case FAAD2_REASON_EMPTY: return "empty";
    case FAAD2_REASON_NONE:
    default:
      return "none";
  }
}

napi_status faad2_decoder_configure_js(
  napi_env env,
  Faad2Decoder *dec,
  const uint8_t *data,
  size_t len,
  bool auto_detect
) {
  faad2_mutex_lock(&dec->lock);
  bool busy = dec->pending_async_jobs > 0;
  if (busy) {
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "Cannot call synchronous method while async decode is in progress");
    return napi_pending_exception;
  }

  faad2_decoder_release_handle_unlocked(dec);

  uint8_t asc_buf[2];
  const uint8_t *asc_ptr = data;
  size_t asc_len = len;

  bool is_adts = len >= 7 && data[0] == 0xFF && (data[1] & 0xF0) == 0xF0;
  if (auto_detect && is_adts) {
    if (!faad2_extract_asc(data, len, asc_buf)) {
      faad2_mutex_unlock(&dec->lock);
      napi_throw_error(env, NULL, "Unable to extract AudioSpecificConfig");
      return napi_pending_exception;
    }
    asc_ptr = asc_buf;
    asc_len = 2;
  } else if (len == 0) {
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "AudioSpecificConfig buffer cannot be empty");
    return napi_pending_exception;
  }

  if (!ensure_scratch_capacity(dec, asc_len + FAAD2_INPUT_PAD)) {
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "Failed to allocate FAAD2 native input buffer");
    return napi_pending_exception;
  }
  memcpy(dec->scratch_buf, asc_ptr, asc_len);
  memset(dec->scratch_buf + asc_len, 0, FAAD2_INPUT_PAD);

  NeAACDecHandle h = NeAACDecOpen();
  if (h == NULL) {
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "Failed to open FAAD2 decoder");
    return napi_pending_exception;
  }

  NeAACDecConfigurationPtr config = NeAACDecGetCurrentConfiguration(h);
  if (config == NULL) {
    NeAACDecClose(h);
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "Failed to get FAAD2 configuration");
    return napi_pending_exception;
  }

  config->outputFormat = FAAD_FMT_FLOAT;
  config->defSampleRate = 48000;

  if (!NeAACDecSetConfiguration(h, config)) {
    NeAACDecClose(h);
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "Failed to set FAAD2 configuration");
    return napi_pending_exception;
  }

  unsigned long samplerate = 0;
  unsigned char channels = 0;
  /* Cast to int8_t because char is unsigned on ARM64 (aarch64), where -1 becomes 255. */
  int8_t init_rc = (int8_t)NeAACDecInit2(h, dec->scratch_buf, (unsigned long)asc_len, &samplerate, &channels);
  if (init_rc < 0) {
    NeAACDecClose(h);
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "Failed to initialize FAAD2 decoder");
    return napi_pending_exception;
  }

  dec->handle = h;
  dec->initialized = true;
  dec->destroyed = false;
  dec->sample_rate = (uint32_t)samplerate;
  dec->channels = (uint8_t)channels;
  dec->last_error_code = 0;
  dec->last_null_reason = FAAD2_REASON_NONE;
  faad2_mutex_unlock(&dec->lock);
  return napi_ok;
}

static napi_value build_decode_result_js(
  napi_env env,
  const float *decoded,
  unsigned long samples,
  uint32_t sample_rate,
  uint8_t channels,
  Faad2OutputFormat format
) {
  napi_value result = NULL;
  if (napi_create_object(env, &result) != napi_ok) {
    return NULL;
  }

  napi_value js_sample_rate = NULL;
  napi_value js_channels = NULL;
  napi_value js_samples_per_channel = NULL;
  uint32_t samples_per_channel = (uint32_t)(samples / channels);

  if (napi_create_uint32(env, sample_rate, &js_sample_rate) != napi_ok ||
      napi_create_uint32(env, (uint32_t)channels, &js_channels) != napi_ok ||
      napi_create_uint32(env, samples_per_channel, &js_samples_per_channel) != napi_ok) {
    return NULL;
  }

  if (format == FAAD2_OUT_FLOAT32) {
    size_t byte_len = (size_t)samples * sizeof(float);
    void *ab_data = NULL;
    napi_value array_buffer = NULL;
    napi_value typed_array = NULL;
    if (napi_create_arraybuffer(env, byte_len, &ab_data, &array_buffer) != napi_ok) {
      return NULL;
    }
    memcpy(ab_data, decoded, byte_len);
    if (napi_create_typedarray(env, napi_float32_array, (size_t)samples, array_buffer, 0, &typed_array) != napi_ok) {
      return NULL;
    }
    napi_set_named_property(env, result, "pcm", typed_array);
    napi_set_named_property(env, result, "sampleRate", js_sample_rate);
    napi_set_named_property(env, result, "channels", js_channels);
    napi_set_named_property(env, result, "samplesPerChannel", js_samples_per_channel);
    return result;
  }

  if (format == FAAD2_OUT_INT16) {
    size_t byte_len = (size_t)samples * sizeof(int16_t);
    void *ab_data = NULL;
    napi_value array_buffer = NULL;
    napi_value typed_array = NULL;
    if (napi_create_arraybuffer(env, byte_len, &ab_data, &array_buffer) != napi_ok) {
      return NULL;
    }
    faad2_float_to_int16_exact(decoded, (int16_t *)ab_data, (size_t)samples);
    if (napi_create_typedarray(env, napi_int16_array, (size_t)samples, array_buffer, 0, &typed_array) != napi_ok) {
      return NULL;
    }
    napi_set_named_property(env, result, "pcm", typed_array);
    napi_set_named_property(env, result, "sampleRate", js_sample_rate);
    napi_set_named_property(env, result, "channels", js_channels);
    napi_set_named_property(env, result, "samplesPerChannel", js_samples_per_channel);
    return result;
  }

  /* FAAD2_OUT_PLANAR */
  napi_value channel_array = NULL;
  if (napi_create_array_with_length(env, (size_t)channels, &channel_array) != napi_ok) {
    return NULL;
  }
  size_t plane_bytes = (size_t)samples_per_channel * sizeof(float);
  for (uint8_t ch = 0; ch < channels; ch++) {
    void *ab_data = NULL;
    napi_value array_buffer = NULL;
    napi_value typed_array = NULL;
    if (napi_create_arraybuffer(env, plane_bytes, &ab_data, &array_buffer) != napi_ok) {
      return NULL;
    }
    float *plane = (float *)ab_data;
    for (uint32_t i = 0; i < samples_per_channel; i++) {
      plane[i] = decoded[(size_t)i * channels + ch];
    }
    if (napi_create_typedarray(env, napi_float32_array, (size_t)samples_per_channel, array_buffer, 0, &typed_array) != napi_ok) {
      return NULL;
    }
    napi_set_element(env, channel_array, (uint32_t)ch, typed_array);
  }
  napi_set_named_property(env, result, "channelData", channel_array);
  napi_set_named_property(env, result, "sampleRate", js_sample_rate);
  napi_set_named_property(env, result, "channels", js_channels);
  return result;
}

napi_value faad2_decoder_decode_sync_js(
  napi_env env,
  Faad2Decoder *dec,
  const uint8_t *data,
  size_t len,
  Faad2OutputFormat format
) {
  faad2_mutex_lock(&dec->lock);
  if (!dec->initialized || dec->handle == NULL || dec->destroyed) {
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "Decoder not initialized. Call configure() first.");
    return NULL;
  }
  if (dec->pending_async_jobs > 0) {
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "Cannot call synchronous method while async decode is in progress");
    return NULL;
  }

  const uint8_t *raw_ptr = NULL;
  size_t raw_len = 0;
  faad2_strip_adts(data, len, &raw_ptr, &raw_len);
  if (raw_len == 0) {
    dec->last_error_code = 0;
    dec->last_null_reason = FAAD2_REASON_EMPTY;
    faad2_mutex_unlock(&dec->lock);
    napi_value null_val = NULL;
    napi_get_null(env, &null_val);
    return null_val;
  }

  if (raw_len > SIZE_MAX - FAAD2_INPUT_PAD || !ensure_scratch_capacity(dec, raw_len + FAAD2_INPUT_PAD)) {
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "Failed to allocate FAAD2 native input buffer");
    return NULL;
  }

  memcpy(dec->scratch_buf, raw_ptr, raw_len);
  memset(dec->scratch_buf + raw_len, 0, FAAD2_INPUT_PAD);

  NeAACDecFrameInfo info;
  memset(&info, 0, sizeof(info));
  void *decoded = NeAACDecDecode(dec->handle, &info, dec->scratch_buf, (unsigned long)raw_len);

  if (decoded == NULL || info.error > 0 || info.samples == 0 || info.channels == 0) {
    if (info.error > 0) {
      dec->last_error_code = info.error;
      dec->last_null_reason = FAAD2_REASON_ERROR;
    } else {
      dec->last_error_code = 0;
      dec->last_null_reason = FAAD2_REASON_PRIMING;
    }
    faad2_mutex_unlock(&dec->lock);
    napi_value null_val = NULL;
    napi_get_null(env, &null_val);
    return null_val;
  }

  dec->last_error_code = 0;
  dec->last_null_reason = FAAD2_REASON_NONE;
  dec->sample_rate = (uint32_t)info.samplerate;
  dec->channels = (uint8_t)info.channels;
  napi_value res = build_decode_result_js(
    env,
    (const float *)decoded,
    info.samples,
    (uint32_t)info.samplerate,
    (uint8_t)info.channels,
    format
  );
  faad2_mutex_unlock(&dec->lock);
  return res;
}

static void worker_run_decoder(void *arg) {
  Faad2Decoder *dec = (Faad2Decoder *)arg;

  for (;;) {
    faad2_mutex_lock(&dec->lock);
    Faad2AsyncJob *job = dec->job_head;
    if (job == NULL) {
      dec->in_flight = false;
      bool need_release = (dec->destroyed && dec->handle != NULL);
      if (need_release) {
        faad2_decoder_release_handle_unlocked(dec);
        dec->last_null_reason = FAAD2_REASON_DESTROYED;
      }
      bool should_free = (dec->finalized && dec->pending_async_jobs == 0);
      faad2_mutex_unlock(&dec->lock);
      if (should_free) {
        faad2_decoder_free(dec);
      }
      return;
    }

    dec->job_head = job->next;
    if (dec->job_head == NULL) {
      dec->job_tail = NULL;
    }
    job->next = NULL;
    if (dec->queued_jobs > 0) {
      dec->queued_jobs--;
    }

    bool destroyed = dec->destroyed;
    NeAACDecHandle handle = dec->handle;
    faad2_mutex_unlock(&dec->lock);

    Faad2EnvState *env_state = job->env_state;
    if (destroyed || handle == NULL || faad2_env_state_is_closing(env_state)) {
      job->cancelled = true;
      faad2_env_state_complete_job(env_state, job);
      continue;
    }

    Faad2FrameOutput *outputs = (Faad2FrameOutput *)calloc(job->frame_count, sizeof(Faad2FrameOutput));
    if (outputs == NULL) {
      job->cancelled = true;
      faad2_env_state_complete_job(env_state, job);
      continue;
    }

    uint32_t last_sr = 0;
    uint8_t last_ch = 0;
    uint8_t last_err = 0;
    Faad2NullReason last_reason = FAAD2_REASON_NONE;
    for (size_t i = 0; i < job->frame_count; i++) {
      Faad2FrameInput *inp = &job->inputs[i];
      if (inp->data == NULL || inp->len == 0) {
        last_err = 0;
        last_reason = FAAD2_REASON_EMPTY;
        outputs[i].error_code = 0;
        outputs[i].null_reason = (uint8_t)FAAD2_REASON_EMPTY;
        continue;
      }
      NeAACDecFrameInfo info;
      memset(&info, 0, sizeof(info));
      void *decoded = NeAACDecDecode(handle, &info, inp->data, (unsigned long)inp->len);
      if (decoded == NULL || info.error > 0 || info.samples == 0 || info.channels == 0) {
        if (info.error > 0) {
          last_err = info.error;
          last_reason = FAAD2_REASON_ERROR;
          outputs[i].error_code = info.error;
          outputs[i].null_reason = (uint8_t)FAAD2_REASON_ERROR;
        } else {
          last_err = 0;
          last_reason = FAAD2_REASON_PRIMING;
          outputs[i].error_code = 0;
          outputs[i].null_reason = (uint8_t)FAAD2_REASON_PRIMING;
        }
        continue;
      }

      size_t total_samples = (size_t)info.samples;
      uint8_t channels = (uint8_t)info.channels;
      uint32_t spc = (uint32_t)(total_samples / channels);
      const float *src = (const float *)decoded;
      void *out_buf = NULL;

      if (job->format == FAAD2_OUT_FLOAT32) {
        size_t bytes = total_samples * sizeof(float);
        out_buf = malloc(bytes);
        if (out_buf != NULL) {
          memcpy(out_buf, src, bytes);
        }
      } else if (job->format == FAAD2_OUT_INT16) {
        size_t bytes = total_samples * sizeof(int16_t);
        out_buf = malloc(bytes);
        if (out_buf != NULL) {
          faad2_float_to_int16_exact(src, (int16_t *)out_buf, total_samples);
        }
      } else {
        size_t bytes = total_samples * sizeof(float);
        out_buf = malloc(bytes);
        if (out_buf != NULL) {
          float *dst = (float *)out_buf;
          for (uint8_t ch = 0; ch < channels; ch++) {
            float *plane = dst + (size_t)ch * spc;
            for (uint32_t s = 0; s < spc; s++) {
              plane[s] = src[(size_t)s * channels + ch];
            }
          }
        }
      }

      if (out_buf != NULL) {
        outputs[i].valid = true;
        outputs[i].error_code = 0;
        outputs[i].null_reason = (uint8_t)FAAD2_REASON_NONE;
        outputs[i].sample_rate = (uint32_t)info.samplerate;
        outputs[i].channels = channels;
        outputs[i].samples_per_channel = spc;
        outputs[i].total_samples = total_samples;
        outputs[i].data = out_buf;
        last_sr = (uint32_t)info.samplerate;
        last_ch = channels;
        last_err = 0;
        last_reason = FAAD2_REASON_NONE;
      }
    }

    job->outputs = outputs;
    faad2_mutex_lock(&dec->lock);
    if (!dec->destroyed) {
      if (last_sr > 0) {
        dec->sample_rate = last_sr;
        dec->channels = last_ch;
      }
      dec->last_error_code = last_err;
      dec->last_null_reason = last_reason;
    }
    faad2_mutex_unlock(&dec->lock);

    faad2_env_state_complete_job(env_state, job);
  }
}

napi_value faad2_decoder_decode_async_js(
  napi_env env,
  napi_value this_arg,
  Faad2Decoder *dec,
  const Faad2FrameInput *raw_inputs,
  size_t frame_count,
  bool is_batch,
  Faad2OutputFormat format,
  bool include_status
) {
  Faad2EnvState *env_state = faad2_env_state_get(env);
  if (env_state == NULL) {
    napi_throw_error(env, NULL, "FAAD2 environment state not initialized");
    return NULL;
  }

  faad2_mutex_lock(&dec->lock);
  if (!dec->initialized || dec->handle == NULL || dec->destroyed) {
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "Decoder not initialized. Call configure() first.");
    return NULL;
  }
  if (dec->queued_jobs >= dec->max_queue_size) {
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "Decoder async queue limit reached (apply backpressure or increase maxQueueSize)");
    return NULL;
  }
  faad2_mutex_unlock(&dec->lock);

  Faad2AsyncJob *job = (Faad2AsyncJob *)calloc(1, sizeof(Faad2AsyncJob));
  if (job == NULL) {
    napi_throw_error(env, NULL, "Failed to allocate async decode job");
    return NULL;
  }

  job->dec = dec;
  job->env_state = env_state;
  job->format = (uint32_t)format;
  job->is_batch = is_batch;
  job->include_status = include_status;
  job->frame_count = frame_count;

  if (frame_count > 0) {
    job->inputs = (Faad2FrameInput *)calloc(frame_count, sizeof(Faad2FrameInput));
    if (job->inputs == NULL) {
      free(job);
      napi_throw_error(env, NULL, "Failed to allocate async decode input array");
      return NULL;
    }
    for (size_t i = 0; i < frame_count; i++) {
      const uint8_t *stripped_ptr = NULL;
      size_t stripped_len = 0;
      faad2_strip_adts(raw_inputs[i].data, raw_inputs[i].len, &stripped_ptr, &stripped_len);
      if (stripped_len == 0) {
        job->inputs[i].data = NULL;
        job->inputs[i].len = 0;
        continue;
      }
      if (stripped_len > SIZE_MAX - FAAD2_INPUT_PAD) {
        faad2_async_job_free(job);
        napi_throw_error(env, NULL, "AAC frame size overflow");
        return NULL;
      }
      uint8_t *copy = (uint8_t *)malloc(stripped_len + FAAD2_INPUT_PAD);
      if (copy == NULL) {
        faad2_async_job_free(job);
        napi_throw_error(env, NULL, "Failed to copy AAC frame for async decode");
        return NULL;
      }
      memcpy(copy, stripped_ptr, stripped_len);
      memset(copy + stripped_len, 0, FAAD2_INPUT_PAD);
      job->inputs[i].data = copy;
      job->inputs[i].len = stripped_len;
    }
  }

  napi_value promise = NULL;
  if (napi_create_promise(env, &job->deferred, &promise) != napi_ok) {
    faad2_async_job_free(job);
    napi_throw_error(env, NULL, "Failed to create async decode promise");
    return NULL;
  }

  bool need_self_ref = false;
  bool need_submit = false;
  faad2_mutex_lock(&dec->lock);
  if (dec->pending_async_jobs == 0 && dec->self_ref == NULL) {
    need_self_ref = true;
  }
  dec->pending_async_jobs++;
  dec->queued_jobs++;
  if (dec->job_tail != NULL) {
    dec->job_tail->next = job;
    dec->job_tail = job;
  } else {
    dec->job_head = job;
    dec->job_tail = job;
  }
  if (!dec->in_flight) {
    dec->in_flight = true;
    need_submit = true;
  }
  faad2_mutex_unlock(&dec->lock);

  if (need_self_ref) {
    napi_ref ref = NULL;
    if (napi_create_reference(env, this_arg, 1, &ref) == napi_ok) {
      faad2_mutex_lock(&dec->lock);
      dec->self_ref = ref;
      faad2_mutex_unlock(&dec->lock);
    }
  }

  faad2_env_state_job_started(env_state);

  if (need_submit) {
    if (!faad2_pool_submit(worker_run_decoder, dec)) {
      /* Roll back in-flight state and resolve job with null so caller doesn't hang. */
      faad2_mutex_lock(&dec->lock);
      dec->in_flight = false;
      Faad2AsyncJob *prev = NULL;
      Faad2AsyncJob *cur = dec->job_head;
      while (cur != NULL) {
        if (cur == job) {
          if (prev != NULL) prev->next = cur->next;
          else dec->job_head = cur->next;
          if (dec->job_tail == cur) dec->job_tail = prev;
          if (dec->queued_jobs > 0) dec->queued_jobs--;
          break;
        }
        prev = cur;
        cur = cur->next;
      }
      faad2_mutex_unlock(&dec->lock);
      job->cancelled = true;
      faad2_env_state_complete_job(env_state, job);
    }
  }

  return promise;
}

void faad2_decoder_destroy(napi_env env, Faad2Decoder *dec) {
  (void)env;
  faad2_mutex_lock(&dec->lock);
  dec->destroyed = true;
  dec->initialized = false;
  dec->last_error_code = 0;
  dec->last_null_reason = FAAD2_REASON_DESTROYED;

  Faad2AsyncJob *cancelled_head = dec->job_head;
  dec->job_head = NULL;
  dec->job_tail = NULL;
  dec->queued_jobs = 0;

  if (!dec->in_flight) {
    faad2_decoder_release_handle_unlocked(dec);
    dec->last_null_reason = FAAD2_REASON_DESTROYED;
  }
  faad2_mutex_unlock(&dec->lock);

  /* Resolve all queued (not-yet-started) jobs with null immediately */
  while (cancelled_head != NULL) {
    Faad2AsyncJob *next = cancelled_head->next;
    cancelled_head->next = NULL;
    cancelled_head->cancelled = true;
    faad2_env_state_complete_job(cancelled_head->env_state, cancelled_head);
    cancelled_head = next;
  }
}
