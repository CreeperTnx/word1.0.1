/* =============================================================
 * opengui — openGUI：游戏 UI 组件库（OpenGL 自绘，彩色暗色主题）
 * 提供：面板、按钮、标签、进度条、信息栏。
 * 深色底 + 青蓝强调色，文字保持高对比度。
 * 坐标系：逻辑像素，左上原点。
 * ============================================================= */
#ifndef OPENGUI_HPP
#define OPENGUI_HPP

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------- 每帧输入状态 ------------------------- */
typedef struct UIInput {
  int mx, my;       /* 鼠标逻辑坐标 */
  int lclick;       /* 本帧左键按下次数（边沿触发，1 次） */
  int rclick;       /* 本帧右键按下次数 */
} UIInput;

/* 开始一帧（记录窗口尺寸与输入状态） */
void ui_begin(float win_w, float win_h, const UIInput *in);

/* ------------------------- 组件 ------------------------- */

typedef struct UIRect { float x, y, w, h; } UIRect;

/* 面板：绘制背景+边框+标题栏，返回内容区 */
UIRect ui_panel(float x, float y, float w, float h, const char *title);

/* 按钮：悬停高亮，被点击时返回 1 */
int ui_button(float x, float y, float w, float h, const char *label);

/* 高对比按钮：深色蒙罩/死亡界面等场景下使用（亮字亮边框） */
int ui_button_hc(float x, float y, float w, float h, const char *label);

/* 标签（可水平居中）/ 进度条（frac 0..1）/ 分隔线 */
void ui_label(float x, float y, float size, const char *text, float gray, int center_x);
void ui_bar(float x, float y, float w, float h, float frac, float gray);
void ui_bar_rgb(float x, float y, float w, float h, float frac,
                float r, float g, float b);
void ui_hline(float x, float y, float w, float gray);

/* 点击命中判断（不绘制） */
int ui_hit(float x, float y, float w, float h);
int ui_hover(float x, float y, float w, float h);

#ifdef __cplusplus
}
#endif

#endif /* OPENGUI_HPP */