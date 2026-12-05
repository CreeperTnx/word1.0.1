/* =============================================================
 * audio.cpp — 程序化音效合成（AudioToolbox AudioQueue）
 * 所有声音都由正弦/噪声/包络现场算出，不依赖任何音频文件。
 * ============================================================= */
#include "audio.hpp"

#include <AudioToolbox/AudioToolbox.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <pthread.h>

#define SR          22050
#define BUF_FRAMES  1024
#define NVOICE      10

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

struct Voice {
  int    active;
  int    id;
  double t;      /* 已播放秒数 */
  double dur;    /* 总时长 */
  float  gain;
};

static Voice            g_voices[NVOICE];
static AudioQueueRef    g_q = nullptr;
static AudioQueueBufferRef g_bufs[3];
static int              g_ok = 0;
static pthread_mutex_t  g_lock = PTHREAD_MUTEX_INITIALIZER;

/* 单个声音的波形（t 秒） */
static float voice_sample(int id, double t, double dur) {
  float env = 1.0f;
  float x = (float)(t / dur);
  if (x > 1) x = 1;
  switch (id) {
    case SFX_HIT: {
      env = expf(-(float)t * 38.0f);
      float n = (rand() / (float)RAND_MAX) * 2.0f - 1.0f;
      return (n * 0.55f + sinf((float)t * 2.0f * (float)M_PI * 95.0f) * 0.45f) * env * 0.55f;
    }
    case SFX_PICKUP: {
      float f = 620.0f + 900.0f * (float)t;
      env = expf(-(float)t * 22.0f);
      return sinf((float)t * 2.0f * (float)M_PI * f) * env * 0.30f;
    }
    case SFX_EAT: {
      float n = (rand() / (float)RAND_MAX) * 2.0f - 1.0f;
      env = expf(-(float)t * 20.0f);
      return (n * 0.7f + sinf((float)t * 2.0f * (float)M_PI * 170.0f) * 0.3f) * env * 0.35f;
    }
    case SFX_HURT: {
      float f = 260.0f - 150.0f * (float)x;
      env = expf(-(float)t * 8.0f);
      return sinf((float)t * 2.0f * (float)M_PI * f) * env * 0.40f;
    }
    case SFX_DEATH: {
      float f = 200.0f - 150.0f * (float)x;
      env = (1.0f - (float)x);
      return sinf((float)t * 2.0f * (float)M_PI * f) * env * 0.45f;
    }
    case SFX_STEP: {
      float n = (rand() / (float)RAND_MAX) * 2.0f - 1.0f;
      env = expf(-(float)t * 90.0f);
      return n * env * 0.16f;
    }
    case SFX_CLICK: {
      env = expf(-(float)t * 120.0f);
      return sinf((float)t * 2.0f * (float)M_PI * 1100.0f) * env * 0.22f;
    }
  }
  return 0.0f;
}

static void aq_callback(void *ud, AudioQueueRef q, AudioQueueBufferRef buf) {
  (void)ud;
  int16_t *out = (int16_t *)buf->mAudioData;
  int n = (int)(buf->mAudioDataBytesCapacity / sizeof(int16_t));
  if (n > BUF_FRAMES) n = BUF_FRAMES;

  pthread_mutex_lock(&g_lock);
  for (int i = 0; i < n; i++) {
    float mix = 0;
    for (int v = 0; v < NVOICE; v++) {
      Voice &vo = g_voices[v];
      if (!vo.active) continue;
      mix += voice_sample(vo.id, vo.t, vo.dur) * vo.gain;
      vo.t += 1.0 / SR;
      if (vo.t >= vo.dur) vo.active = 0;
    }
    if (mix > 1.0f) mix = 1.0f;
    if (mix < -1.0f) mix = -1.0f;
    out[i] = (int16_t)(mix * 32767.0f);
  }
  pthread_mutex_unlock(&g_lock);

  buf->mAudioDataByteSize = n * sizeof(int16_t);
  AudioQueueEnqueueBuffer(q, buf, 0, nullptr);
}

void audio_init(void) {
  if (g_ok) return;

  AudioStreamBasicDescription fmt;
  memset(&fmt, 0, sizeof(fmt));
  fmt.mSampleRate = SR;
  fmt.mFormatID = kAudioFormatLinearPCM;
  fmt.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
  fmt.mBitsPerChannel = 16;
  fmt.mChannelsPerFrame = 1;
  fmt.mFramesPerPacket = 1;
  fmt.mBytesPerFrame = 2;
  fmt.mBytesPerPacket = 2;

  if (AudioQueueNewOutput(&fmt, aq_callback, nullptr, nullptr, nullptr, 0, &g_q) != noErr) {
    g_q = nullptr;
    return;
  }
  for (int i = 0; i < 3; i++) {
    if (AudioQueueAllocateBuffer(g_q, BUF_FRAMES * sizeof(int16_t), &g_bufs[i]) != noErr) {
      AudioQueueDispose(g_q, true);
      g_q = nullptr;
      return;
    }
    memset(g_bufs[i]->mAudioData, 0, BUF_FRAMES * sizeof(int16_t));
    g_bufs[i]->mAudioDataByteSize = BUF_FRAMES * sizeof(int16_t);
    AudioQueueEnqueueBuffer(g_q, g_bufs[i], 0, nullptr);
  }
  if (AudioQueueStart(g_q, nullptr) != noErr) {
    AudioQueueDispose(g_q, true);
    g_q = nullptr;
    return;
  }
  g_ok = 1;
}

void audio_shutdown(void) {
  if (!g_ok) return;
  AudioQueueStop(g_q, true);
  AudioQueueDispose(g_q, true);
  g_q = nullptr;
  g_ok = 0;
}

void audio_sfx(int id) {
  if (!g_ok || id < 0 || id >= SFX_COUNT) return;
  double dur = 0.2;
  switch (id) {
    case SFX_HIT:    dur = 0.20; break;
    case SFX_PICKUP: dur = 0.16; break;
    case SFX_EAT:    dur = 0.18; break;
    case SFX_HURT:   dur = 0.30; break;
    case SFX_DEATH:  dur = 0.90; break;
    case SFX_STEP:   dur = 0.07; break;
    case SFX_CLICK:  dur = 0.06; break;
  }
  pthread_mutex_lock(&g_lock);
  int slot = -1;
  for (int i = 0; i < NVOICE; i++) {
    if (!g_voices[i].active) { slot = i; break; }
  }
  if (slot < 0) slot = 0;   /* 满了就覆盖第一个 */
  g_voices[slot].active = 1;
  g_voices[slot].id = id;
  g_voices[slot].t = 0;
  g_voices[slot].dur = dur;
  g_voices[slot].gain = 1.0f;
  pthread_mutex_unlock(&g_lock);
}
