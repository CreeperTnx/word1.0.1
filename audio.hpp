/* =============================================================
 * audio.hpp — 程序化音效（无音频素材）
 * 用 AudioToolbox 的 AudioQueue 实时合成短音效。
 * ============================================================= */
#pragma once

enum {
  SFX_HIT = 0,   /* 击中生物 */
  SFX_PICKUP,    /* 拾取 */
  SFX_EAT,       /* 进食 */
  SFX_HURT,      /* 玩家受伤 */
  SFX_DEATH,     /* 死亡 */
  SFX_STEP,      /* 脚步 */
  SFX_CLICK,     /* 界面确认 */
  SFX_COUNT
};

void audio_init(void);
void audio_shutdown(void);
void audio_sfx(int id);
