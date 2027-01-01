#include <node_api.h>
#include <stdlib.h>
#include "decoder.h"
#include "thread_pool.h"
#include "async_dispatch.h"

static bool get_bytes_arg(napi_env env, napi_value val, const uint8_t **out_data, size_t *out_len) {
  bool is_buffer = false;
  if (napi_is_buffer(env, val, &is_buffer) == napi_ok && is_buffer) {
    void *data = NULL;
    size_t len = 0;
    if (napi_get_buffer_info(env, val, &data, &len) == napi_ok) {
      *out_data = (const uint8_t *)data;
      *out_len = len;
      return true;
    }
    return false;
  }

  bool is_typedarray = false;
  if (napi_is_typedarray(env, val, &is_typedarray) == napi_ok && is_typedarray) {
    napi_typedarray_type type;
    size_t length = 0;
    void *data = NULL;
    napi_value ab = NULL;
    size_t byte_offset = 0;
    if (napi_get_typedarray_info(env, val, &type, &length, &data, &ab, &byte_offset) == napi_ok) {
      size_t elem_size = 1;
      switch (type) {
        case napi_int16_array:
        case napi_uint16_array:
          elem_size = 2;
          break;
        case napi_int32_array:
        case napi_uint32_array:
        case napi_float32_array:
          elem_size = 4;
          break;
        case napi_float64_array:
        case napi_bigint64_array:
        case napi_biguint64_array:
          elem_size = 8;
          break;
        default:
          elem_size = 1;
          break;
      }
      *out_data = (const uint8_t *)data;
      *out_len = length * elem_size;
      return true;
    }
    return false;
  }

  bool is_ab = false;
  if (napi_is_arraybuffer(env, val, &is_ab) == napi_ok && is_ab) {
    void *data = NULL;
    size_t len = 0;
    if (napi_get_arraybuffer_info(env, val, &data, &len) == napi_ok) {
      *out_data = (const uint8_t *)data;
      *out_len = len;
      return true;
    }
    return false;
  }

  napi_throw_type_error(env, NULL, "Expected Buffer, Uint8Array, or ArrayBuffer");
  return false;
}

static void decoder_finalize(napi_env env, void *finalize_data, void *finalize_hint) {
  (void)env;
  (void)finalize_hint;
  Faad2Decoder *dec = (Faad2Decoder *)finalize_data;
  if (dec == NULL) return;

  bool should_free = false;
  faad2_mutex_lock(&dec->lock);
  dec->finalized = true;
  dec->destroyed = true;
  dec->initialized = false;
  should_free = (!dec->in_flight && dec->pending_async_jobs == 0);
  faad2_mutex_unlock(&dec->lock);

  if (should_free) {
    faad2_decoder_free(dec);
  }
}

static Faad2Decoder *unwrap_decoder(napi_env env, napi_value this_arg) {
  void *ptr = NULL;
  if (napi_unwrap(env, this_arg, &ptr) != napi_ok || ptr == NULL) {
    napi_throw_error(env, NULL, "Invalid FAAD2 decoder instance");
    return NULL;
  }
  return (Faad2Decoder *)ptr;
}

static napi_value js_decoder_ctor(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value args[1];
  napi_value this_arg = NULL;
  if (napi_get_cb_info(env, info, &argc, args, &this_arg, NULL) != napi_ok) {
    return NULL;
  }

  uint32_t max_queue_size = FAAD2_DEFAULT_MAX_QUEUE;
  if (argc >= 1) {
    napi_valuetype t;
    if (napi_typeof(env, args[0], &t) == napi_ok && t == napi_number) {
      napi_get_value_uint32(env, args[0], &max_queue_size);
    }
  }

  Faad2Decoder *dec = faad2_decoder_create(max_queue_size);
  if (dec == NULL) {
    napi_throw_error(env, NULL, "Failed to allocate FAAD2 decoder");
    return NULL;
  }

  if (napi_wrap(env, this_arg, dec, decoder_finalize, NULL, NULL) != napi_ok) {
    faad2_decoder_free(dec);
    napi_throw_error(env, NULL, "Failed to wrap FAAD2 decoder");
    return NULL;
  }

  return this_arg;
}

static napi_value js_decoder_configure(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2];
  napi_value this_arg = NULL;
  if (napi_get_cb_info(env, info, &argc, args, &this_arg, NULL) != napi_ok) {
    return NULL;
  }

  Faad2Decoder *dec = unwrap_decoder(env, this_arg);
  if (dec == NULL) return NULL;
  if (argc < 1) {
    napi_throw_type_error(env, NULL, "configure() requires an AudioSpecificConfig or ADTS frame buffer");
    return NULL;
  }

  const uint8_t *data = NULL;
  size_t len = 0;
  if (!get_bytes_arg(env, args[0], &data, &len)) return NULL;

  bool auto_detect = true;
  if (argc >= 2) {
    napi_valuetype t;
    if (napi_typeof(env, args[1], &t) == napi_ok && t != napi_undefined) {
      if (napi_get_value_bool(env, args[1], &auto_detect) != napi_ok) {
        napi_throw_type_error(env, NULL, "autoDetect must be a boolean");
        return NULL;
      }
    }
  }

  if (faad2_decoder_configure_js(env, dec, data, len, auto_detect) != napi_ok) return NULL;

  napi_value undefined = NULL;
  napi_get_undefined(env, &undefined);
  return undefined;
}

static napi_value js_decoder_decode_sync(napi_env env, napi_callback_info info) {
  size_t argc = 2;
  napi_value args[2];
  napi_value this_arg = NULL;
  if (napi_get_cb_info(env, info, &argc, args, &this_arg, NULL) != napi_ok) return NULL;

  Faad2Decoder *dec = unwrap_decoder(env, this_arg);
  if (dec == NULL) return NULL;
  if (argc < 1) {
    napi_throw_type_error(env, NULL, "decode() requires a frame buffer");
    return NULL;
  }

  const uint8_t *data = NULL;
  size_t len = 0;
  if (!get_bytes_arg(env, args[0], &data, &len)) return NULL;

  uint32_t fmt = 0;
  if (argc >= 2) napi_get_value_uint32(env, args[1], &fmt);
  if (fmt > FAAD2_OUT_PLANAR) fmt = FAAD2_OUT_FLOAT32;

  return faad2_decoder_decode_sync_js(env, dec, data, len, (Faad2OutputFormat)fmt);
}

static napi_value js_decoder_decode_async(napi_env env, napi_callback_info info) {
  size_t argc = 3;
  napi_value args[3];
  napi_value this_arg = NULL;
  if (napi_get_cb_info(env, info, &argc, args, &this_arg, NULL) != napi_ok) return NULL;

  Faad2Decoder *dec = unwrap_decoder(env, this_arg);
  if (dec == NULL) return NULL;
  if (argc < 1) {
    napi_throw_type_error(env, NULL, "decodeAsync() requires a frame buffer or array of frame buffers");
    return NULL;
  }

  uint32_t fmt = 0;
  if (argc >= 2) napi_get_value_uint32(env, args[1], &fmt);
  if (fmt > FAAD2_OUT_PLANAR) fmt = FAAD2_OUT_FLOAT32;

  bool include_status = false;
  if (argc >= 3) {
    napi_valuetype t;
    if (napi_typeof(env, args[2], &t) == napi_ok && t == napi_boolean) {
      napi_get_value_bool(env, args[2], &include_status);
    }
  }

  bool is_array = false;
  if (napi_is_array(env, args[0], &is_array) == napi_ok && is_array) {
    uint32_t count = 0;
    napi_get_array_length(env, args[0], &count);
    Faad2FrameInput *raw_inputs = NULL;
    if (count > 0) {
      raw_inputs = (Faad2FrameInput *)calloc(count, sizeof(Faad2FrameInput));
      if (raw_inputs == NULL) {
        napi_throw_error(env, NULL, "Failed to allocate batch frame list");
        return NULL;
      }
      for (uint32_t i = 0; i < count; i++) {
        napi_value elem = NULL;
        napi_get_element(env, args[0], i, &elem);
        const uint8_t *data = NULL;
        size_t len = 0;
        if (!get_bytes_arg(env, elem, &data, &len)) {
          free(raw_inputs);
          return NULL;
        }
        raw_inputs[i].data = (uint8_t *)data;
        raw_inputs[i].len = len;
      }
    }
    napi_value promise = faad2_decoder_decode_async_js(
      env, this_arg, dec, raw_inputs, (size_t)count, true, (Faad2OutputFormat)fmt, include_status
    );
    free(raw_inputs);
    return promise;
  }

  const uint8_t *data = NULL;
  size_t len = 0;
  if (!get_bytes_arg(env, args[0], &data, &len)) return NULL;
  Faad2FrameInput single = { (uint8_t *)data, len };
  return faad2_decoder_decode_async_js(
    env, this_arg, dec, &single, 1, false, (Faad2OutputFormat)fmt, include_status
  );
}

static napi_value js_decoder_reset(napi_env env, napi_callback_info info) {
  napi_value this_arg = NULL;
  if (napi_get_cb_info(env, info, NULL, NULL, &this_arg, NULL) != napi_ok) return NULL;
  Faad2Decoder *dec = unwrap_decoder(env, this_arg);
  if (dec == NULL) return NULL;

  faad2_mutex_lock(&dec->lock);
  if (dec->pending_async_jobs > 0 || dec->in_flight) {
    faad2_mutex_unlock(&dec->lock);
    napi_throw_error(env, NULL, "Cannot call synchronous method while async decode is in progress");
    return NULL;
  }
  faad2_decoder_release_handle_unlocked(dec);
  faad2_mutex_unlock(&dec->lock);

  napi_value undefined = NULL;
  napi_get_undefined(env, &undefined);
  return undefined;
}

static napi_value js_decoder_destroy(napi_env env, napi_callback_info info) {
  napi_value this_arg = NULL;
  if (napi_get_cb_info(env, info, NULL, NULL, &this_arg, NULL) != napi_ok) return NULL;
  Faad2Decoder *dec = unwrap_decoder(env, this_arg);
  if (dec == NULL) return NULL;

  faad2_decoder_destroy(env, dec);

  napi_value undefined = NULL;
  napi_get_undefined(env, &undefined);
  return undefined;
}

static napi_value js_decoder_get_initialized(napi_env env, napi_callback_info info) {
  napi_value this_arg = NULL;
  if (napi_get_cb_info(env, info, NULL, NULL, &this_arg, NULL) != napi_ok) return NULL;
  Faad2Decoder *dec = unwrap_decoder(env, this_arg);
  if (dec == NULL) return NULL;
  faad2_mutex_lock(&dec->lock);
  bool init = (dec->initialized && !dec->destroyed);
  faad2_mutex_unlock(&dec->lock);
  napi_value val = NULL;
  napi_get_boolean(env, init, &val);
  return val;
}

static napi_value js_decoder_get_sample_rate(napi_env env, napi_callback_info info) {
  napi_value this_arg = NULL;
  if (napi_get_cb_info(env, info, NULL, NULL, &this_arg, NULL) != napi_ok) return NULL;
  Faad2Decoder *dec = unwrap_decoder(env, this_arg);
  if (dec == NULL) return NULL;
  faad2_mutex_lock(&dec->lock);
  uint32_t sr = dec->sample_rate;
  faad2_mutex_unlock(&dec->lock);
  napi_value val = NULL;
  napi_create_uint32(env, sr, &val);
  return val;
}

static napi_value js_decoder_get_channels(napi_env env, napi_callback_info info) {
  napi_value this_arg = NULL;
  if (napi_get_cb_info(env, info, NULL, NULL, &this_arg, NULL) != napi_ok) return NULL;
  Faad2Decoder *dec = unwrap_decoder(env, this_arg);
  if (dec == NULL) return NULL;
  faad2_mutex_lock(&dec->lock);
  uint8_t ch = dec->channels;
  faad2_mutex_unlock(&dec->lock);
  napi_value val = NULL;
  napi_create_uint32(env, (uint32_t)ch, &val);
  return val;
}

static napi_value js_decoder_get_last_error_code(napi_env env, napi_callback_info info) {
  napi_value this_arg = NULL;
  if (napi_get_cb_info(env, info, NULL, NULL, &this_arg, NULL) != napi_ok) return NULL;
  Faad2Decoder *dec = unwrap_decoder(env, this_arg);
  if (dec == NULL) return NULL;
  faad2_mutex_lock(&dec->lock);
  uint8_t code = dec->last_error_code;
  faad2_mutex_unlock(&dec->lock);
  napi_value val = NULL;
  napi_create_uint32(env, (uint32_t)code, &val);
  return val;
}

static napi_value js_decoder_get_last_error_message(napi_env env, napi_callback_info info) {
  napi_value this_arg = NULL;
  if (napi_get_cb_info(env, info, NULL, NULL, &this_arg, NULL) != napi_ok) return NULL;
  Faad2Decoder *dec = unwrap_decoder(env, this_arg);
  if (dec == NULL) return NULL;
  faad2_mutex_lock(&dec->lock);
  uint8_t code = dec->last_error_code;
  faad2_mutex_unlock(&dec->lock);
  napi_value val = NULL;
  if (code == 0) {
    napi_get_null(env, &val);
    return val;
  }
  const char *msg = NeAACDecGetErrorMessage(code);
  if (msg == NULL) {
    napi_get_null(env, &val);
    return val;
  }
  napi_create_string_utf8(env, msg, NAPI_AUTO_LENGTH, &val);
  return val;
}

static napi_value js_decoder_get_last_null_reason(napi_env env, napi_callback_info info) {
  napi_value this_arg = NULL;
  if (napi_get_cb_info(env, info, NULL, NULL, &this_arg, NULL) != napi_ok) return NULL;
  Faad2Decoder *dec = unwrap_decoder(env, this_arg);
  if (dec == NULL) return NULL;
  faad2_mutex_lock(&dec->lock);
  Faad2NullReason reason = dec->last_null_reason;
  faad2_mutex_unlock(&dec->lock);
  napi_value val = NULL;
  napi_create_string_utf8(env, faad2_null_reason_str(reason), NAPI_AUTO_LENGTH, &val);
  return val;
}

static napi_value js_float32_to_int16_for_test(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value args[1];
  if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok || argc < 1) {
    napi_throw_type_error(env, NULL, "Expected Float32Array");
    return NULL;
  }
  napi_typedarray_type type;
  size_t length = 0;
  void *data = NULL;
  napi_value ab = NULL;
  size_t byte_offset = 0;
  if (napi_get_typedarray_info(env, args[0], &type, &length, &data, &ab, &byte_offset) != napi_ok ||
      type != napi_float32_array) {
    napi_throw_type_error(env, NULL, "Expected Float32Array");
    return NULL;
  }
  void *out_data = NULL;
  napi_value out_ab = NULL;
  napi_value out_ta = NULL;
  if (napi_create_arraybuffer(env, length * sizeof(int16_t), &out_data, &out_ab) != napi_ok) {
    return NULL;
  }
  faad2_float_to_int16_exact((const float *)data, (int16_t *)out_data, length);
  if (napi_create_typedarray(env, napi_int16_array, length, out_ab, 0, &out_ta) != napi_ok) {
    return NULL;
  }
  return out_ta;
}

static napi_value js_get_capabilities(napi_env env, napi_callback_info info) {
  (void)info;
  napi_value val = NULL;
  napi_create_uint32(env, (uint32_t)NeAACDecGetCapabilities(), &val);
  return val;
}

static napi_value js_get_version(napi_env env, napi_callback_info info) {
  (void)info;
  napi_value val = NULL;
  napi_create_string_utf8(env, PACKAGE_VERSION, NAPI_AUTO_LENGTH, &val);
  return val;
}

static napi_value js_configure_thread_pool(napi_env env, napi_callback_info info) {
  size_t argc = 1;
  napi_value args[1];
  if (napi_get_cb_info(env, info, &argc, args, NULL, NULL) != napi_ok) return NULL;
  uint32_t requested = 0;
  if (argc >= 1) {
    napi_valuetype t;
    if (napi_typeof(env, args[0], &t) == napi_ok && t == napi_number) {
      napi_get_value_uint32(env, args[0], &requested);
    }
  }
  uint32_t effective = faad2_pool_configure(requested);
  napi_value val = NULL;
  napi_create_uint32(env, effective, &val);
  return val;
}

static napi_value init_addon(napi_env env, napi_value exports) {
  if (faad2_env_state_init(env) == NULL) {
    napi_throw_error(env, NULL, "Failed to initialize FAAD2 per-env async state");
    return NULL;
  }

  napi_property_descriptor class_props[] = {
    { "configure", NULL, js_decoder_configure, NULL, NULL, NULL, napi_default, NULL },
    { "decodeSync", NULL, js_decoder_decode_sync, NULL, NULL, NULL, napi_default, NULL },
    { "decodeAsync", NULL, js_decoder_decode_async, NULL, NULL, NULL, napi_default, NULL },
    { "reset", NULL, js_decoder_reset, NULL, NULL, NULL, napi_default, NULL },
    { "destroy", NULL, js_decoder_destroy, NULL, NULL, NULL, napi_default, NULL },
    { "initialized", NULL, NULL, js_decoder_get_initialized, NULL, NULL, napi_default, NULL },
    { "sampleRate", NULL, NULL, js_decoder_get_sample_rate, NULL, NULL, napi_default, NULL },
    { "channels", NULL, NULL, js_decoder_get_channels, NULL, NULL, napi_default, NULL },
    { "lastErrorCode", NULL, NULL, js_decoder_get_last_error_code, NULL, NULL, napi_default, NULL },
    { "lastErrorMessage", NULL, NULL, js_decoder_get_last_error_message, NULL, NULL, napi_default, NULL },
    { "lastNullReason", NULL, NULL, js_decoder_get_last_null_reason, NULL, NULL, napi_default, NULL }
  };

  napi_value decoder_ctor = NULL;
  if (napi_define_class(
        env,
        "NativeDecoder",
        NAPI_AUTO_LENGTH,
        js_decoder_ctor,
        NULL,
        sizeof(class_props) / sizeof(class_props[0]),
        class_props,
        &decoder_ctor
      ) != napi_ok) {
    return NULL;
  }

  napi_property_descriptor module_props[] = {
    { "NativeDecoder", NULL, NULL, NULL, NULL, decoder_ctor, napi_default, NULL },
    { "getCapabilities", NULL, js_get_capabilities, NULL, NULL, NULL, napi_default, NULL },
    { "getVersion", NULL, js_get_version, NULL, NULL, NULL, napi_default, NULL },
    { "configureThreadPool", NULL, js_configure_thread_pool, NULL, NULL, NULL, napi_default, NULL },
    { "_float32ToInt16ForTest", NULL, js_float32_to_int16_for_test, NULL, NULL, NULL, napi_default, NULL }
  };

  if (napi_define_properties(
        env,
        exports,
        sizeof(module_props) / sizeof(module_props[0]),
        module_props
      ) != napi_ok) {
    return NULL;
  }

  return exports;
}

NAPI_MODULE(NODE_GYP_MODULE_NAME, init_addon)
