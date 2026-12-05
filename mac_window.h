/* =============================================================
 * mac_window — macOS 窗口层 shim（唯一用到 Objective-C 的文件）
 * 负责：创建窗口 + OpenGL 上下文、事件循环、键盘/鼠标输入回调。
 * 对上层（C++）只暴露 C 接口，见 mac_window.h
 * ============================================================= */
#ifndef MAC_WINDOW_H
#define MAC_WINDOW_H

#ifdef __cplusplus
extern "C" {
#endif

/* 输入回调表，全部可选；由游戏端填写后传入 win_open */
typedef struct WinCallbacks {
  void (*on_render)(void);               /* GL 上下文已就绪，执行绘制 */
  void (*on_frame)(double dt);           /* 逻辑帧（约 60Hz），dt 秒 */
  void (*on_key)(int key, int is_down);  /* 按键按下/抬起（key 见 word_api.h） */
  void (*on_mouse)(int x, int y, int button, int is_down); /* 逻辑坐标，左上为原点 */
  void (*on_move)(int x, int y);                        /* 鼠标移动（悬停） */
  void (*on_mouse_delta)(double dx, double dy);         /* 光标捕获时的相对位移（第一人称视角） */
  void (*on_scroll)(double dy);                          /* 滚轮 */
  void (*on_resize)(int w, int h);      /* 窗口逻辑尺寸变化 */
  void (*on_focus)(int focused);        /* 窗口获得/失去焦点 */
} WinCallbacks;

/* 打开窗口（宽高为逻辑像素）。失败返回 0 */
int  win_open(int w, int h, const char *title, const WinCallbacks *cb);
/* 进入 Cocoa 事件循环（阻塞），直到窗口关闭 */
void win_run(void);
/* 请求关闭窗口 / 设置标题 */
void win_close(void);
void win_set_title(const char *title);

/* 捕获/释放鼠标（第一人称视角）：捕获后光标隐藏并锁定，鼠标只产生相对位移 */
void win_capture_cursor(int capture);

#ifdef __cplusplus
}
#endif

#endif /* MAC_WINDOW_H */