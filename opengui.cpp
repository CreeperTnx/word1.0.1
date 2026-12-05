/* =============================================================
 * opengui.cpp — 见 opengui.hpp
 * 深色底 + 青蓝强调色的彩色 UI 主题。
 * ============================================================= */
#include "opengui.hpp"
#include "render.hpp"
#include "audio.hpp"

#include <cstdio>
#include <cstring>

/* ------------------------- 彩色调色板 ------------------------- */
#define C_PANEL_BG_R   0.10f
#define C_PANEL_BG_G   0.11f
#define C_PANEL_BG_B   0.15f
#define C_PANEL_EDGE_R 0.34f
#define C_PANEL_EDGE_G 0.45f
#define C_PANEL_EDGE_B 0.54f
#define C_TITLE_BAR_R  0.10f
#define C_TITLE_BAR_G  0.24f
#define C_TITLE_BAR_B  0.31f
#define C_TITLE_TX_R   0.82f
#define C_TITLE_TX_G   0.94f
#define C_TITLE_TX_B   0.98f
#define C_BTN_BG_R     0.16f
#define C_BTN_BG_G     0.20f
#define C_BTN_BG_B     0.27f
#define C_BTN_HOVER_R  0.16f
#define C_BTN_HOVER_G  0.40f
#define C_BTN_HOVER_B  0.47f
#define C_BTN_EDGE_R   0.38f
#define C_BTN_EDGE_G   0.54f
#define C_BTN_EDGE_B   0.60f
#define C_BTN_TEXT_R   0.88f
#define C_BTN_TEXT_G   0.91f
#define C_BTN_TEXT_B   0.95f
#define C_BTN_TEXT_H_R 1.00f
#define C_BTN_TEXT_H_G 1.00f
#define C_BTN_TEXT_H_B 1.00f

static float g_w = 1280, g_h = 800;
static UIInput g_in;

void ui_begin(float win_w, float win_h, const UIInput *in) {
  g_w = win_w; g_h = win_h;
  if (in) g_in = *in; else memset(&g_in, 0, sizeof(g_in));
}

int ui_hit(float x, float y, float w, float h) {
  if (g_in.lclick > 0 &&
      g_in.mx >= x && g_in.mx <= x + w && g_in.my >= y && g_in.my <= y + h) {
    audio_sfx(SFX_CLICK);
    return 1;
  }
  return 0;
}

int ui_hover(float x, float y, float w, float h) {
  return g_in.mx >= x && g_in.mx <= x + w && g_in.my >= y && g_in.my <= y + h;
}

UIRect ui_panel(float x, float y, float w, float h, const char *title) {
  r_fill_rect_rgb(x, y, w, h, C_PANEL_BG_R, C_PANEL_BG_G, C_PANEL_BG_B);
  r_fill_rect_rgb(x, y, w, 1.5f, C_PANEL_EDGE_R, C_PANEL_EDGE_G, C_PANEL_EDGE_B);
  r_fill_rect_rgb(x, y + h - 1.5f, w, 1.5f, C_PANEL_EDGE_R, C_PANEL_EDGE_G, C_PANEL_EDGE_B);
  r_fill_rect_rgb(x, y, 1.5f, h, C_PANEL_EDGE_R, C_PANEL_EDGE_G, C_PANEL_EDGE_B);
  r_fill_rect_rgb(x + w - 1.5f, y, 1.5f, h, C_PANEL_EDGE_R, C_PANEL_EDGE_G, C_PANEL_EDGE_B);
  if (title && title[0]) {
    r_fill_rect_rgb(x + 1, y + 1, w - 2, 30, C_TITLE_BAR_R, C_TITLE_BAR_G, C_TITLE_BAR_B);
    r_text_rgb(x + 12, y + 5, 18, title, C_TITLE_TX_R, C_TITLE_TX_G, C_TITLE_TX_B, 0);
    UIRect r = {x + 6, y + 36, w - 12, h - 42};
    return r;
  }
  UIRect r = {x + 6, y + 6, w - 12, h - 12};
  return r;
}

int ui_button(float x, float y, float w, float h, const char *label) {
  int hover = ui_hover(x, y, w, h);
  if (hover) r_fill_rect_rgb(x, y, w, h, C_BTN_HOVER_R, C_BTN_HOVER_G, C_BTN_HOVER_B);
  else       r_fill_rect_rgb(x, y, w, h, C_BTN_BG_R, C_BTN_BG_G, C_BTN_BG_B);
  r_fill_rect_rgb(x, y, w, 1.2f, C_BTN_EDGE_R, C_BTN_EDGE_G, C_BTN_EDGE_B);
  r_fill_rect_rgb(x, y + h - 1.2f, w, 1.2f, C_BTN_EDGE_R, C_BTN_EDGE_G, C_BTN_EDGE_B);
  r_fill_rect_rgb(x, y, 1.2f, h, C_BTN_EDGE_R, C_BTN_EDGE_G, C_BTN_EDGE_B);
  r_fill_rect_rgb(x + w - 1.2f, y, 1.2f, h, C_BTN_EDGE_R, C_BTN_EDGE_G, C_BTN_EDGE_B);
  if (hover)
    r_text_rgb(x + w * 0.5f, y + h * 0.5f - 9, (float)(h * 0.46f), label,
               C_BTN_TEXT_H_R, C_BTN_TEXT_H_G, C_BTN_TEXT_H_B, 1);
  else
    r_text_rgb(x + w * 0.5f, y + h * 0.5f - 9, (float)(h * 0.46f), label,
               C_BTN_TEXT_R, C_BTN_TEXT_G, C_BTN_TEXT_B, 1);
  return ui_hit(x, y, w, h);
}

int ui_button_hc(float x, float y, float w, float h, const char *label) {
  /* 高对比版本：深色蒙罩上依然清晰 */
  int hover = ui_hover(x, y, w, h);
  if (hover) r_fill_rect_rgb(x, y, w, h, 0.18f, 0.52f, 0.42f);
  else       r_fill_rect_rgb(x, y, w, h, 0.14f, 0.18f, 0.22f);
  r_fill_rect_rgb(x, y, w, 1.5f, 0.80f, 0.88f, 0.86f);
  r_fill_rect_rgb(x, y + h - 1.5f, w, 1.5f, 0.80f, 0.88f, 0.86f);
  r_fill_rect_rgb(x, y, 1.5f, h, 0.80f, 0.88f, 0.86f);
  r_fill_rect_rgb(x + w - 1.5f, y, 1.5f, h, 0.80f, 0.88f, 0.86f);
  r_text_rgb(x + w * 0.5f, y + h * 0.5f - 9, (float)(h * 0.46f), label,
             hover ? 1.0f : 0.92f, 1.0f, 0.96f, 1);
  return ui_hit(x, y, w, h);
}

void ui_label(float x, float y, float size, const char *text, float gray, int center_x) {
  r_text(x, y, size, text, gray, center_x);
}

void ui_bar(float x, float y, float w, float h, float frac, float gray) {
  ui_bar_rgb(x, y, w, h, frac, gray, gray, gray);
}

void ui_bar_rgb(float x, float y, float w, float h, float frac,
                float r, float g, float b) {
  r_fill_rect_rgb(x, y, w, h, 0.05f, 0.06f, 0.08f);
  r_fill_rect_rgb(x, y, w, 1.0f, 0.30f, 0.36f, 0.42f);
  r_fill_rect_rgb(x, y + h - 1.0f, w, 1.0f, 0.30f, 0.36f, 0.42f);
  r_fill_rect_rgb(x, y, 1.0f, h, 0.30f, 0.36f, 0.42f);
  r_fill_rect_rgb(x + w - 1.0f, y, 1.0f, h, 0.30f, 0.36f, 0.42f);
  if (frac > 1.0f) frac = 1.0f;
  if (frac > 0.01f) r_fill_rect_rgb(x + 2, y + 2, (w - 4) * frac, h - 4, r, g, b);
}

void ui_hline(float x, float y, float w, float gray) {
  r_fill_rect(x, y, w, 1, gray);
}
