#include "async_dispatch.h"
#include "decoder.h"

#include <stdlib.h>
#include <string.h>

void faad2_async_job_free(Faad2AsyncJob *job) {
  if (job == NULL) return;
  if (job->inputs != NULL) {
    for (size_t i = 0; i < job->frame_count; i++) {
      free(job->inputs[i].data);
    }
    free(job->inputs);
  }
  if (job->outputs != NULL) {
    for (size_t i = 0; i < job->frame_count; i++) {
      free(job->outputs[i].data);
    }
    free(job->outputs);
  }
  free(job);
}

static void env_state_destroy_mem(Faad2EnvState *state) {
  faad2_mutex_destroy(&state->lock);
  free(state);
}

void faad2_env_state_ref(Faad2EnvState *state) {
  faad2_mutex_lock(&state->lock);
  state->refcount++;
  faad2_mutex_unlock(&state->lock);
}

void faad2_env_state_unref(Faad2EnvState *state) {
  bool should_free = false;
  faad2_mutex_lock(&state->lock);
  if (state->refcount > 0) {
    state->refcount--;
  }
  should_free = (state->refcount == 0);
  faad2_mutex_unlock(&state->lock);
  if (should_free) {
    env_state_destroy_mem(state);
  }
}

bool faad2_env_state_is_closing(Faad2EnvState *state) {
  faad2_mutex_lock(&state->lock);
  bool closing = state->closing;
  faad2_mutex_unlock(&state->lock);
  return closing;
}

void faad2_env_state_job_started(Faad2EnvState *state) {
  bool need_ref = false;
  faad2_mutex_lock(&state->lock);
  if (state->active_jobs == 0) {
    need_ref = true;
  }
  state->active_jobs++;
  state->refcount++;
  faad2_mutex_unlock(&state->lock);

  if (need_ref && state->tsfn != NULL) {
    napi_ref_threadsafe_function(state->env, state->tsfn);
  }
}

static napi_value build_frame_output_js(napi_env env, const Faad2FrameOutput *out, uint32_t format) {
  if (!out->valid || out->data == NULL || out->channels == 0 || out->total_samples == 0) {
    napi_value null_val = NULL;
    napi_get_null(env, &null_val);
    return null_val;
  }

  napi_value result = NULL;
  if (napi_create_object(env, &result) != napi_ok) return NULL;

  napi_value js_sample_rate = NULL;
  napi_value js_channels = NULL;
  napi_value js_samples_per_channel = NULL;
  napi_create_uint32(env, out->sample_rate, &js_sample_rate);
  napi_create_uint32(env, (uint32_t)out->channels, &js_channels);
  napi_create_uint32(env, out->samples_per_channel, &js_samples_per_channel);

  if (format == FAAD2_OUT_FLOAT32) {
    size_t byte_len = out->total_samples * sizeof(float);
    void *ab_data = NULL;
    napi_value ab = NULL;
    napi_value ta = NULL;
    if (napi_create_arraybuffer(env, byte_len, &ab_data, &ab) != napi_ok) return NULL;
    memcpy(ab_data, out->data, byte_len);
    if (napi_create_typedarray(env, napi_float32_array, out->total_samples, ab, 0, &ta) != napi_ok) return NULL;
    napi_set_named_property(env, result, "pcm", ta);
    napi_set_named_property(env, result, "sampleRate", js_sample_rate);
    napi_set_named_property(env, result, "channels", js_channels);
    napi_set_named_property(env, result, "samplesPerChannel", js_samples_per_channel);
    return result;
  }

  if (format == FAAD2_OUT_INT16) {
    size_t byte_len = out->total_samples * sizeof(int16_t);
    void *ab_data = NULL;
    napi_value ab = NULL;
    napi_value ta = NULL;
    if (napi_create_arraybuffer(env, byte_len, &ab_data, &ab) != napi_ok) return NULL;
    memcpy(ab_data, out->data, byte_len);
    if (napi_create_typedarray(env, napi_int16_array, out->total_samples, ab, 0, &ta) != napi_ok) return NULL;
    napi_set_named_property(env, result, "pcm", ta);
    napi_set_named_property(env, result, "sampleRate", js_sample_rate);
    napi_set_named_property(env, result, "channels", js_channels);
    napi_set_named_property(env, result, "samplesPerChannel", js_samples_per_channel);
    return result;
  }

  /* FAAD2_OUT_PLANAR: out->data holds contiguous planes [ch0..., ch1...] */
  napi_value ch_arr = NULL;
  if (napi_create_array_with_length(env, (size_t)out->channels, &ch_arr) != napi_ok) return NULL;
  size_t plane_bytes = (size_t)out->samples_per_channel * sizeof(float);
  const float *src_base = (const float *)out->data;
  for (uint8_t ch = 0; ch < out->channels; ch++) {
    void *ab_data = NULL;
    napi_value ab = NULL;
    napi_value ta = NULL;
    if (napi_create_arraybuffer(env, plane_bytes, &ab_data, &ab) != napi_ok) return NULL;
    memcpy(ab_data, src_base + (size_t)ch * out->samples_per_channel, plane_bytes);
    if (napi_create_typedarray(env, napi_float32_array, (size_t)out->samples_per_channel, ab, 0, &ta) != napi_ok) {
      return NULL;
    }
    napi_set_element(env, ch_arr, (uint32_t)ch, ta);
  }
  napi_set_named_property(env, result, "channelData", ch_arr);
  napi_set_named_property(env, result, "sampleRate", js_sample_rate);
  napi_set_named_property(env, result, "channels", js_channels);
  return result;
}

static napi_value wrap_with_status_js(
  napi_env env,
  napi_value result_val,
  Faad2NullReason reason,
  uint8_t error_code
) {
  napi_value obj = NULL;
  if (napi_create_object(env, &obj) != napi_ok) return NULL;
  if (result_val == NULL) napi_get_null(env, &result_val);

  napi_value js_reason = NULL;
  napi_value js_err_code = NULL;
  napi_value js_err_msg = NULL;
  napi_create_string_utf8(env, faad2_null_reason_str(reason), NAPI_AUTO_LENGTH, &js_reason);
  napi_create_uint32(env, (uint32_t)error_code, &js_err_code);
  if (error_code > 0) {
    const char *msg = NeAACDecGetErrorMessage(error_code);
    if (msg != NULL) {
      napi_create_string_utf8(env, msg, NAPI_AUTO_LENGTH, &js_err_msg);
    } else {
      napi_get_null(env, &js_err_msg);
    }
  } else {
    napi_get_null(env, &js_err_msg);
  }

  napi_set_named_property(env, obj, "result", result_val);
  napi_set_named_property(env, obj, "reason", js_reason);
  napi_set_named_property(env, obj, "errorCode", js_err_code);
  napi_set_named_property(env, obj, "errorMessage", js_err_msg);
  return obj;
}

static void resolve_job_js(napi_env env, Faad2EnvState *state, Faad2AsyncJob *job) {
  napi_value resolution = NULL;

  if (job->is_batch) {
    if (napi_create_array_with_length(env, job->frame_count, &resolution) == napi_ok) {
      for (size_t i = 0; i < job->frame_count; i++) {
        napi_value item = NULL;
        Faad2NullReason reason = FAAD2_REASON_DESTROYED;
        uint8_t err_code = 0;
        if (job->cancelled || job->outputs == NULL) {
          napi_get_null(env, &item);
          reason = FAAD2_REASON_DESTROYED;
          err_code = 0;
        } else {
          item = build_frame_output_js(env, &job->outputs[i], job->format);
          reason = (Faad2NullReason)job->outputs[i].null_reason;
          err_code = job->outputs[i].error_code;
        }
        if (item == NULL) {
          napi_get_null(env, &item);
        }
        if (job->include_status) {
          item = wrap_with_status_js(env, item, reason, err_code);
          if (item == NULL) napi_get_null(env, &item);
        }
        napi_set_element(env, resolution, (uint32_t)i, item);
      }
    }
  } else {
    Faad2NullReason reason = FAAD2_REASON_DESTROYED;
    uint8_t err_code = 0;
    if (job->cancelled || job->outputs == NULL || job->frame_count == 0) {
      napi_get_null(env, &resolution);
      reason = FAAD2_REASON_DESTROYED;
      err_code = 0;
    } else {
      resolution = build_frame_output_js(env, &job->outputs[0], job->format);
      reason = (Faad2NullReason)job->outputs[0].null_reason;
      err_code = job->outputs[0].error_code;
      if (resolution == NULL) {
        napi_get_null(env, &resolution);
      }
    }
    if (job->include_status) {
      resolution = wrap_with_status_js(env, resolution, reason, err_code);
    }
  }

  /* Never reject on destroy() / cancel — resolve with null (or array of nulls). */
  if (resolution == NULL) {
    napi_get_null(env, &resolution);
  }
  napi_resolve_deferred(env, job->deferred, resolution);

  /* Update decoder bookkeeping */
  Faad2Decoder *dec = job->dec;
  napi_ref ref_to_delete = NULL;
  bool should_free_dec = false;

  faad2_mutex_lock(&dec->lock);
  if (dec->pending_async_jobs > 0) {
    dec->pending_async_jobs--;
  }
  if (dec->pending_async_jobs == 0 && dec->self_ref != NULL) {
    ref_to_delete = dec->self_ref;
    dec->self_ref = NULL;
  }
  if (dec->pending_async_jobs == 0 && !dec->in_flight && dec->finalized) {
    should_free_dec = true;
  }
  faad2_mutex_unlock(&dec->lock);

  if (ref_to_delete != NULL) {
    napi_delete_reference(env, ref_to_delete);
  }
  if (should_free_dec) {
    faad2_decoder_free(dec);
  }

  /* Update env active_jobs / unref TSFN when idle */
  bool need_unref = false;
  faad2_mutex_lock(&state->lock);
  if (state->active_jobs > 0) {
    state->active_jobs--;
    if (state->active_jobs == 0) {
      need_unref = true;
    }
  }
  faad2_mutex_unlock(&state->lock);

  if (need_unref && state->tsfn != NULL) {
    napi_unref_threadsafe_function(env, state->tsfn);
  }

  faad2_async_job_free(job);
  faad2_env_state_unref(state);
}

static void tsfn_call_js(napi_env env, napi_value js_cb, void *context, void *data) {
  (void)js_cb;
  (void)data;
  Faad2EnvState *state = (Faad2EnvState *)context;
  if (state == NULL) return;

  faad2_mutex_lock(&state->lock);
  if (state->closing || env == NULL) {
    Faad2AsyncJob *j = state->completed_head;
    state->completed_head = NULL;
    state->completed_tail = NULL;
    state->notify_scheduled = false;
    faad2_mutex_unlock(&state->lock);
    while (j != NULL) {
      Faad2AsyncJob *next = j->next;
      faad2_async_job_free(j);
      faad2_env_state_unref(state);
      j = next;
    }
    return;
  }

  Faad2AsyncJob *batch = state->completed_head;
  state->completed_head = NULL;
  state->completed_tail = NULL;
  state->notify_scheduled = false;
  faad2_mutex_unlock(&state->lock);

  while (batch != NULL) {
    Faad2AsyncJob *next = batch->next;
    batch->next = NULL;
    resolve_job_js(env, state, batch);
    batch = next;
  }
}

void faad2_env_state_complete_job(Faad2EnvState *state, Faad2AsyncJob *job) {
  bool schedule = false;
  bool discarded = false;

  faad2_mutex_lock(&state->lock);
  if (state->closing) {
    discarded = true;
  } else {
    job->next = NULL;
    if (state->completed_tail != NULL) {
      state->completed_tail->next = job;
      state->completed_tail = job;
    } else {
      state->completed_head = job;
      state->completed_tail = job;
    }
    if (!state->notify_scheduled) {
      state->notify_scheduled = true;
      schedule = true;
    }
  }
  faad2_mutex_unlock(&state->lock);

  if (discarded) {
    Faad2Decoder *dec = job->dec;
    bool should_free_dec = false;
    faad2_mutex_lock(&dec->lock);
    if (dec->pending_async_jobs > 0) {
      dec->pending_async_jobs--;
    }
    if (dec->pending_async_jobs == 0 && !dec->in_flight && dec->finalized) {
      should_free_dec = true;
    }
    faad2_mutex_unlock(&dec->lock);
    if (should_free_dec) {
      faad2_decoder_free(dec);
    }
    faad2_async_job_free(job);
    faad2_env_state_unref(state);
    return;
  }

  if (schedule && state->tsfn != NULL) {
    napi_status st = napi_call_threadsafe_function(state->tsfn, NULL, napi_tsfn_nonblocking);
    if (st != napi_ok) {
      /* Env is likely shutting down / aborting TSFN. */
      faad2_mutex_lock(&state->lock);
      state->notify_scheduled = false;
      faad2_mutex_unlock(&state->lock);
    }
  }
}

static void env_cleanup_hook(void *arg) {
  Faad2EnvState *state = (Faad2EnvState *)arg;
  if (state == NULL) return;

  faad2_mutex_lock(&state->lock);
  state->closing = true;
  Faad2AsyncJob *pending = state->completed_head;
  state->completed_head = NULL;
  state->completed_tail = NULL;
  state->notify_scheduled = false;
  napi_threadsafe_function tsfn = state->tsfn;
  state->tsfn = NULL;
  faad2_mutex_unlock(&state->lock);

  if (tsfn != NULL) {
    napi_release_threadsafe_function(tsfn, napi_tsfn_abort);
  }

  while (pending != NULL) {
    Faad2AsyncJob *next = pending->next;
    Faad2Decoder *dec = pending->dec;
    bool should_free_dec = false;
    faad2_mutex_lock(&dec->lock);
    if (dec->pending_async_jobs > 0) {
      dec->pending_async_jobs--;
    }
    if (dec->pending_async_jobs == 0 && !dec->in_flight && dec->finalized) {
      should_free_dec = true;
    }
    faad2_mutex_unlock(&dec->lock);
    if (should_free_dec) {
      faad2_decoder_free(dec);
    }
    faad2_async_job_free(pending);
    faad2_env_state_unref(state);
    pending = next;
  }

  /* Release the env's own ref. If worker jobs are still in flight, the last one
     to finish will free state safely without touching N-API. */
  faad2_env_state_unref(state);
}

Faad2EnvState *faad2_env_state_init(napi_env env) {
  Faad2EnvState *state = (Faad2EnvState *)calloc(1, sizeof(Faad2EnvState));
  if (state == NULL) return NULL;

  state->env = env;
  state->refcount = 1;
  faad2_mutex_init(&state->lock);

  napi_value resource_name = NULL;
  if (napi_create_string_utf8(env, "faad2_native_async", NAPI_AUTO_LENGTH, &resource_name) != napi_ok) {
    env_state_destroy_mem(state);
    return NULL;
  }

  napi_status st = napi_create_threadsafe_function(
    env,
    NULL,
    NULL,
    resource_name,
    0,
    1,
    NULL,
    NULL,
    state,
    tsfn_call_js,
    &state->tsfn
  );
  if (st != napi_ok) {
    env_state_destroy_mem(state);
    return NULL;
  }

  /* Idle decoder must not keep the Node.js event loop alive. */
  napi_unref_threadsafe_function(env, state->tsfn);

  if (napi_set_instance_data(env, state, NULL, NULL) != napi_ok) {
    napi_release_threadsafe_function(state->tsfn, napi_tsfn_abort);
    env_state_destroy_mem(state);
    return NULL;
  }

  if (napi_add_env_cleanup_hook(env, env_cleanup_hook, state) != napi_ok) {
    napi_release_threadsafe_function(state->tsfn, napi_tsfn_abort);
    env_state_destroy_mem(state);
    return NULL;
  }

  return state;
}

Faad2EnvState *faad2_env_state_get(napi_env env) {
  void *data = NULL;
  if (napi_get_instance_data(env, &data) != napi_ok) {
    return NULL;
  }
  return (Faad2EnvState *)data;
}
