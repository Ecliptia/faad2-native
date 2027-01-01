#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "neaacdec.h"
#include "platform_sync.h"
#include "thread_pool.h"

#define INPUT_PAD 64
#define MAX_FRAMES 64

typedef struct Frame {
  uint8_t *data;
  size_t len;
} Frame;

typedef struct Fixture {
  const char *path;
  Frame frames[MAX_FRAMES];
  size_t count;
  uint8_t asc[2];
  bool has_asc;
  unsigned long expected_sr;
} Fixture;

typedef struct TaskCtx {
  const Fixture *fx;
  int task_id;
} TaskCtx;

static faad2_mutex_t g_done_lock;
static faad2_cond_t g_done_cond;
static int g_remaining = 0;
static int g_failures = 0;

static bool load_fixture(Fixture *fx, const char *path, unsigned long expected_sr) {
  memset(fx, 0, sizeof(*fx));
  fx->path = path;
  fx->expected_sr = expected_sr;

  FILE *f = fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "Failed to open fixture: %s\n", path);
    return false;
  }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (sz <= 0) {
    fclose(f);
    return false;
  }

  uint8_t *buf = (uint8_t *)malloc((size_t)sz);
  if (!buf || fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
    free(buf);
    fclose(f);
    return false;
  }
  fclose(f);

  size_t off = 0;
  while (off + 7 <= (size_t)sz && fx->count < MAX_FRAMES) {
    uint16_t sync = (uint16_t)(((uint16_t)buf[off] << 4) | (buf[off + 1] >> 4));
    if (sync != 0xFFF) break;
    uint8_t prot_absent = (uint8_t)(buf[off + 1] & 0x01);
    size_t hdr_len = prot_absent ? 7 : 9;
    size_t frame_len = (((size_t)(buf[off + 3] & 0x03)) << 11) |
                       ((size_t)buf[off + 4] << 3) |
                       ((size_t)(buf[off + 5] >> 5) & 0x07);
    if (frame_len <= hdr_len || off + frame_len > (size_t)sz) break;

    if (!fx->has_asc) {
      uint8_t profile = (uint8_t)(((buf[off + 2] >> 6) & 0x03) + 1);
      uint8_t sr_idx = (uint8_t)((buf[off + 2] >> 2) & 0x0F);
      uint8_t ch_cfg = (uint8_t)(((buf[off + 2] & 0x01) << 2) | ((buf[off + 3] >> 6) & 0x03));
      fx->asc[0] = (uint8_t)((profile << 3) | (sr_idx >> 1));
      fx->asc[1] = (uint8_t)(((sr_idx & 0x01) << 7) | (ch_cfg << 3));
      fx->has_asc = true;
    }

    size_t payload_len = frame_len - hdr_len;
    uint8_t *copy = (uint8_t *)malloc(payload_len + INPUT_PAD);
    if (!copy) break;
    memcpy(copy, buf + off + hdr_len, payload_len);
    memset(copy + payload_len, 0, INPUT_PAD);
    fx->frames[fx->count].data = copy;
    fx->frames[fx->count].len = payload_len;
    fx->count++;
    off += frame_len;
  }

  free(buf);
  return fx->count >= 4 && fx->has_asc;
}

static void free_fixture(Fixture *fx) {
  for (size_t i = 0; i < fx->count; i++) {
    free(fx->frames[i].data);
  }
}

static void run_task(void *arg) {
  TaskCtx *ctx = (TaskCtx *)arg;
  const Fixture *fx = ctx->fx;
  bool ok = true;

  NeAACDecHandle h = NeAACDecOpen();
  if (!h) {
    ok = false;
  } else {
    NeAACDecConfigurationPtr cfg = NeAACDecGetCurrentConfiguration(h);
    if (!cfg) {
      ok = false;
    } else {
      cfg->outputFormat = FAAD_FMT_FLOAT;
      cfg->defSampleRate = 48000;
      if (!NeAACDecSetConfiguration(h, cfg)) {
        ok = false;
      } else {
        unsigned long sr = 0;
        unsigned char ch = 0;
        uint8_t asc_pad[2 + INPUT_PAD];
        memset(asc_pad, 0, sizeof(asc_pad));
        memcpy(asc_pad, fx->asc, 2);
        if ((int8_t)NeAACDecInit2(h, asc_pad, 2, &sr, &ch) < 0) {
          ok = false;
        } else {
          int decoded_count = 0;
          for (size_t i = 0; i < fx->count; i++) {
            NeAACDecFrameInfo info;
            memset(&info, 0, sizeof(info));
            void *pcm = NeAACDecDecode(h, &info, fx->frames[i].data, (unsigned long)fx->frames[i].len);
            if (pcm && info.error == 0 && info.samples > 0) {
              if (info.samplerate != fx->expected_sr) {
                fprintf(stderr, "Task %d (%s): unexpected sr=%lu expected=%lu\n",
                        ctx->task_id, fx->path, info.samplerate, fx->expected_sr);
                ok = false;
                break;
              }
              decoded_count++;
            }
          }
          if (decoded_count == 0) {
            fprintf(stderr, "Task %d (%s): decoded 0 frames\n", ctx->task_id, fx->path);
            ok = false;
          }
          /* Also exercise corrupted + truncated input under TSan */
          uint8_t junk[32 + INPUT_PAD];
          memset(junk, 0, sizeof(junk));
          junk[0] = 0xFF;
          junk[1] = 0xAA;
          NeAACDecFrameInfo junk_info;
          memset(&junk_info, 0, sizeof(junk_info));
          (void)NeAACDecDecode(h, &junk_info, junk, 32);
        }
      }
    }
    NeAACDecClose(h);
  }

  free(ctx);
  faad2_mutex_lock(&g_done_lock);
  if (!ok) g_failures++;
  g_remaining--;
  if (g_remaining == 0) {
    faad2_cond_signal(&g_done_cond);
  }
  faad2_mutex_unlock(&g_done_lock);
}

int main(void) {
  Fixture fixtures[4];
  const char *paths[4] = {
    "test/fixtures/lc_44100_stereo.aac",
    "test/fixtures/lc_44100_mono.aac",
    "test/fixtures/heaac_lab.aac",
    "test/fixtures/heaac_v2_44100_stereo.aac"
  };

  for (int i = 0; i < 4; i++) {
    if (!load_fixture(&fixtures[i], paths[i], 44100)) {
      return 1;
    }
  }

  faad2_mutex_init(&g_done_lock);
  faad2_cond_init(&g_done_cond);

  uint32_t workers = faad2_pool_configure(8);
  const int total_tasks = 64;
  g_remaining = total_tasks;

  for (int i = 0; i < total_tasks; i++) {
    TaskCtx *ctx = (TaskCtx *)malloc(sizeof(TaskCtx));
    if (!ctx) return 1;
    ctx->fx = &fixtures[i % 4];
    ctx->task_id = i;
    if (!faad2_pool_submit(run_task, ctx)) {
      free(ctx);
      return 1;
    }
  }

  faad2_mutex_lock(&g_done_lock);
  while (g_remaining > 0) {
    faad2_cond_wait(&g_done_cond, &g_done_lock);
  }
  int failures = g_failures;
  faad2_mutex_unlock(&g_done_lock);

  faad2_cond_destroy(&g_done_cond);
  faad2_mutex_destroy(&g_done_lock);
  for (int i = 0; i < 4; i++) {
    free_fixture(&fixtures[i]);
  }

  if (failures > 0) {
    fprintf(stderr, "TSAN harness FAILED (%d failures)\n", failures);
    return 1;
  }
  printf("TSAN harness PASSED (%d concurrent tasks across %u worker threads, 0 suppressions)\n",
         total_tasks, workers);
  return 0;
}
